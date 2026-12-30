#include "mirror.h"

/**
 * Tell whether the window is laid out from right to left.
 * @return (bool)
 */
bool mirrored(void) { return words_language()->rtl; }

/**
 * Turn a place across the window into one of the layout, or one of the layout into a place in the
 * window: the same either way.
 * @param w (const Win*)
 * @param x (f32)
 * @return (f32)
 */
f32 mirror_x(const Win* w, f32 x) { return mirrored() ? w->w - x : x; }

/**
 * Turn a rect of the layout into the place where it is in the window, or back.
 * @param w (const Win*)
 * @param r (Rect)
 * @return (Rect) an empty one as it is
 */
Rect mirror_rect(const Win* w, Rect r) {
    if (mirrored() && !rect_empty(r))
        r.x = w->w - r.x - r.w;
    return r;
}

/**
 * Turn a place across a box that keeps its own direction, as a page or a text field does.
 * @param box (Rect)
 * @param x (f32)
 * @return (f32)
 */
f32 mirror_in(Rect box, f32 x) { return mirrored() ? 2 * box.x + box.w - x : x; }

/**
 * Turn a rect across a box that keeps its own direction.
 * @param box (Rect)
 * @param r (Rect)
 * @return (Rect)
 */
Rect mirror_rect_in(Rect box, Rect r) {
    if (mirrored())
        r.x = 2 * box.x + box.w - r.x - r.w;
    return r;
}

/**
 * Return where a rect of a page is in the layout.
 * @param page (Rect) the place of the page in the layout
 * @param r (Rect) from the left upper corner of the page
 * @return (Rect)
 */
Rect mirror_page(Rect page, Rect r) {
    r.x += page.x;
    r.y += page.y;
    return mirror_rect_in(page, r);
}

/**
 * Return the command of an arrow key as the layout means it.
 * @param cmd (Str)
 * @return (Str)
 */
Str mirror_arrow(Str cmd) {
    if (mirrored() && str_eq(cmd, S("moveLeft")))
        return S("moveRight");
    if (mirrored() && str_eq(cmd, S("moveRight")))
        return S("moveLeft");
    return cmd;
}

/**
 * Return the virtual key of a left or right arrow as a menu means it.
 * @param vk (int)
 * @return (int)
 */
int mirror_key(int vk) { return mirrored() && (vk == 123 || vk == 124) ? 247 - vk : vk; }

/**
 * Return the left edge of a menu that opens at a place of the window, towards the end of the line.
 * @param at (f32)
 * @param width (f32)
 * @param wide (f32) of the window
 * @return (f32)
 */
f32 mirror_menu_x(f32 at, f32 width, f32 wide) {
    const f32 from = mirrored() ? wide - at : at;
    const f32 x    = MAX(4, from + width > wide - 4 ? from - width : from);
    return mirrored() ? wide - x - width : x;
}

/**
 * Return how far the text of a field starts from its left edge: at the other end, from right to
 * left.
 * @param box (Rect) of the text
 * @param full (f32) width of the text
 * @return (f32)
 */
f32 mirror_lead(Rect box, f32 full) { return mirrored() ? MAX(0, box.w - 2 - full) : 0; }

/**
 * Make a canvas that takes places of the window take those of the layout.
 * @param w (const Win*)
 * @param c (Canvas*)
 * @return (void)
 */
void mirror_canvas(const Win* w, Canvas* c) {
    if (mirrored())
        canvas_concat(c, (Mat){-1, 0, 0, 1, w->w, 0});
}

/**
 * Mirror a canvas within a rect: for a picture that is made apart from the window.
 * @param c (Canvas*)
 * @param r (Rect)
 * @return (void)
 */
void mirror_canvas_in(Canvas* c, Rect r) {
    if (mirrored())
        canvas_concat(c, (Mat){-1, 0, 0, 1, 2 * r.x + r.w, 0});
}

/**
 * Draw a picture that is not turned around, also on a mirrored canvas.
 * @param c (Canvas*)
 * @param s (const Surface*)
 * @param src (Rect)
 * @param dst (Rect)
 * @param smooth (bool)
 * @return (void)
 */
void mirror_image(Canvas* c, const Surface* s, Rect src, Rect dst, bool smooth) {
    canvas_save(c);
    mirror_upright(c, dst);
    canvas_draw_image(c, s, src, dst, smooth);
    canvas_restore(c);
}
