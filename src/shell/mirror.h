#ifndef SHELL_MIRROR_H
#define SHELL_MIRROR_H
#include "shell.h"

bool mirrored(void);
f32 mirror_x(const Win* w, f32 x);
Rect mirror_rect(const Win* w, Rect r);
f32 mirror_in(Rect box, f32 x);
Rect mirror_rect_in(Rect box, Rect r);
Rect mirror_page(Rect page, Rect r);
Str mirror_arrow(Str cmd);
int mirror_key(int vk);
f32 mirror_menu_x(f32 at, f32 width, f32 wide);
f32 mirror_lead(Rect box, f32 full);
void mirror_canvas(const Win* w, Canvas* c);
void mirror_canvas_in(Canvas* c, Rect r);

/**
 * Let what is drawn next in a rect of a mirrored canvas read as it is, in the same place.
 * @param c (Canvas*)
 * @param r (Rect)
 * @return (void)
 */
static inline void mirror_upright(Canvas* c, Rect r) {
    if (canvas_transform(c).a < 0)
        canvas_concat(c, (Mat){-1, 0, 0, 1, 2 * r.x + r.w, 0});
}

void mirror_image(Canvas* c, const Surface* s, Rect src, Rect dst, bool smooth);
#endif
