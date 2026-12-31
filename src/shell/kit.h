#ifndef SHELL_KIT_H
#define SHELL_KIT_H
#include "shell.h"
#include <math.h>

#define STRIP_H 40.f
#define SIDE_ROW (app.touch ? 44.f : app.prof.set.compact ? 26.f : 32.f)
#define SIDE_STEP (app.touch ? 46.f : app.prof.set.compact ? 27.f : 34.f)
#define FADE 18.f
#define SIDE_FOOT (app.touch ? 54.f : 42.f)
#define PAGE_GAP 6.f
#define PEEK_HEAD 40.f
#define CAPTION_H 32.f

extern const TextStyle T_TAB, T_TAB_ON, T_SMALL, T_BODY, T_BOLD;

/**
 * Tell whether a point is in a rect.
 * @param r (Rect)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
static inline bool in(Rect r, f32 x, f32 y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

/**
 * Return a rect enlarged by d on every side.
 * @param r (Rect)
 * @param d (f32)
 * @return (Rect)
 */
static inline Rect grow(Rect r, f32 d) {
    return (Rect){r.x - d, r.y - d, r.w + 2 * d, r.h + 2 * d};
}

/**
 * Round a coordinate to a device pixel.
 * @param v (f32)
 * @param dpr (f32)
 * @return (f32)
 */
static inline f32 snap(f32 v, f32 dpr) { return roundf(v * dpr) / dpr; }

bool hot(Win* w, u8 kind, int i);
bool down(Win* w, u8 kind, int i);
void paint_hot(Win* w, Canvas* c, const Theme* t, Rect r, f32 rad, u8 kind, int i);
void paint_warm(Win* w, Canvas* c, const Theme* t, Rect r, f32 rad, u8 kind, u8 inner, int i);
void tab_paint_alone(Win* w, Canvas* c, int i);
void button(Win* w, Canvas* c, const Theme* t, u8 kind, Rect r, Icon ic, bool enabled, f32 size);
void site_icon(Canvas* c, const Theme* t, const Surface* s, Str url, f32 cx, f32 cy, f32 size);
void paint_tab_icon(Canvas* c, const Theme* t, Tab* tab, f32 x, f32 y, f64 now);
void paint_text_field(Win* w, Canvas* c, const Theme* t, TextField* f, Rect box, bool focused,
                      const char* hint, f64 now);
void paint_security(Win* w, Canvas* c, const Theme* t, const Tab* tab, Str url);
void paint_url(Canvas* c, const Theme* t, const Tab* tab, Str url, Rect box);
void paint_load_bar(Canvas* c, const Theme* t, const Tab* tab, Rect r);
void paint_reader(Win* w, Canvas* c, const Theme* t, const Tab* tab);
void paint_star(Win* w, Canvas* c, const Theme* t, Str url);
void paint_addr(Win* w, Canvas* c, const Theme* t, f64 now);
void paint_nav(Win* w, Canvas* c, const Theme* t);
void paint_downloads_button(Win* w, Canvas* c, const Theme* t);
void paint_held(Win* w, Canvas* c, const Theme* t, int i);
void paint_suggestions(Win* w, Canvas* c, const Theme* t);
void suggestion_text(const Suggest* s, Str* title, Buf* note);
void paint_fade(Canvas* c, const Theme* t, Rect r, Point to, f32 more);
void paint_card(Canvas* c, const Theme* t, Rect r, f32 rad, f32 px);
bool star_shown(Win* w);
bool shield_shown(Win* w);
bool is_insecure(const Tab* tab, Str url);
void size_text(Buf* b, i64 n);
Str site_of(Str url);
bool reader_shown(Win* w);
f32 caption_width(const Win* w);
void caption_layout(Win* w, Geom* g);
HitId caption_hit(Win* w, f32 x, f32 y);
void caption_paint(Win* w, Canvas* c);
void caption_name(Win* w, int i, Buf* out);
void quick_layout(Win* w, Geom* g, f32* x, f32* right);
void quick_paint(Win* w, Canvas* c, f64 now);
bool quick_loads(Win* w);
f32 side_width(const Win* w);
bool side_docked(const Win* w);
void side_layout(Win* w, Geom* g);
HitId side_hit(Win* w, f32 x, f32 y);
Rect side_rect(Win* w, HitId h);
bool side_animate(Win* w, f32 dt);
void side_paint_alone(Win* w, Canvas* c, const Theme* t, int i);
void side_paint(Win* w, Canvas* c, f64 now);
void side_paint_list(Win* w, Canvas* c, const Theme* t, f64 now);
Rect side_close_rect(Win* w, int i);
Rect side_reach(const Win* w, Rect r);
f32 phone_side(const Win* w);
void phone_layout(Win* w, Geom* g);
HitId phone_hit(Win* w, f32 x, f32 y);
void phone_name(Win* w, int i, Buf* b);
void phone_paint(Win* w, Canvas* c);
void phone_grips_paint(Win* w, Canvas* c);
int phone_grip_at(Win* w, f32 x, f32 y);
f32 swipe_share(const Win* w, int* to);
bool swipe_animate(Win* w, f32 dt);
bool swipe_paint(Win* w, Canvas* c, const Theme* t);
Theme private_palette(bool dark, bool active, Color accent);
f32 private_top(const Win* w);
f32 private_row(Geom* g, f32 y);
f32 private_chip(Geom* g, f32 right, f32 y);
void private_paint(Win* w, Canvas* c, const Theme* t);
void private_paint_top(Win* w, Canvas* c);
f32 tab_share(const Tab* t);
f32 folders_layout(Win* w, f32 x, f32 width);
bool folders_animate(Win* w, f32 dt);
void folders_settle(Win* w);
Rect folder_rect(Win* w, int i);
Rect folder_name_box(Win* w);
const char* folder_field_name(const Win* w);
void folder_paint_name(Win* w, Canvas* c, const Theme* t, f64 now);
HitId folder_hit(Win* w, f32 x, f32 y);
void folder_label(const Win* w, int i, Buf* b);
void folders_paint(Win* w, Canvas* c, const Theme* t, bool lifted, f64 now);
void fullpage_layout(Win* w, Geom* g);
void fullpage_paint(Win* w, Canvas* c);
void overlay_layout(Win* w, Geom* g);
HitId peek_hit(Win* w, f32 x, f32 y);
void paint_command_card(Win* w, Canvas* c, const Theme* t, f64 now);
void paint_peek(Win* w, Canvas* c, const Theme* t);
void paint_toast(Win* w, Canvas* c, const Theme* t);
#define TOAST_HOT .22f
Color toast_color(const Theme* t);
#define VIEW_ICON 20.f
void panes_layout(Win* w, Geom* g);
HitId panes_hit(Win* w, f32 x, f32 y);
Rect panes_bar(const Geom* g, int i);
Rect panes_rect(const Geom* g, int i);
Rect panes_divider(const Geom* g, int i);
int panes_lit(Win* w);
void panes_name(Win* w, int i, Buf* b);
bool panes_animate(Win* w, f32 dt);
void panes_paint_bar(Win* w, Canvas* c, int i);
void panes_paint_divider(Win* w, Canvas* c, const Theme* t, int i);
void panes_paint_landing(Win* w, Canvas* c, const Theme* t);
f32 panes_icons_w(const Tab* t);
void panes_icons(Canvas* c, const Theme* t, Tab* tab, f32 x, f32 y, f64 now);
void switch_layout(Win* w);
Rect switch_rect(const Win* w, int i);
int switch_hit(const Win* w, f32 x, f32 y);
void switch_name(const Win* w, int i, Buf* b);
void switch_paint(Win* w, Canvas* c, const Theme* t);
void preview_paint(Win* w, Canvas* c, const Theme* t);
void site_layout(Win* w, Geom* g);
HitId site_hit(Win* w, f32 x, f32 y);
bool site_animate(Win* w, f32 dt);
void site_paint(Win* w, Canvas* c, const Theme* t);
void paint_quiet(Canvas* c, const Theme* t, Rect r, f32 px);
void paint_switch(Canvas* c, const Theme* t, Rect r, f32 on);
#define QUIET .07f
f32 shield_width(Win* w);
void host_text(Str host, f32 room, Buf* out);
void paint_shield(Win* w, Canvas* c, const Theme* t, const Tab* tab);
f32 permit_icon_layout(Win* w, Geom* g, f32 end, f32 y);
void permit_layout(Win* w, Geom* g);
HitId permit_hit(const Win* w, f32 x, f32 y);
bool permit_animate(Win* w, f32 dt);
void permit_paint(Win* w, Canvas* c, const Theme* t);
void paint_permit_icon(Win* w, Canvas* c, const Theme* t);
void paint_recording(Canvas* c, const Theme* t, const Tab* tab, f32 x, f32 y);
Icon permit_icon_of(u32 what);
f32 ext_bar_layout(Win* w, Geom* g, f32 right, f32 y);
f32 ext_side_layout(Win* w, Geom* g, Rect r);
HitId ext_hit(const Geom* g, f32 x, f32 y);
void ext_paint(Win* w, Canvas* c, const Theme* t);
void ext_popup_layout(Win* w, Geom* g);
void ext_popup_paint(Win* w, Canvas* c, const Theme* t);
Rect stuck_drawn(const Win* w);
void stuck_paint(Win* w, Canvas* c, const Theme* t);
HitId boost_hit(const Geom* g, f32 x, f32 y);
Rect boost_drawn(const Win* w);
bool boost_animate(Win* w, f32 dt);
void boost_name(Win* w, int control, Buf* b);
bool boost_chosen(Win* w, int control);
void boost_paint(Win* w, Canvas* c, const Theme* t);
#endif
