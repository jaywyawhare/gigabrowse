#include "shell.h"
#include "mirror.h"

#define TAU 6.2831853f
#define ROUND(r) ((f32[8]){r, r, r, r, r, r, r, r})

/**
 * Return an opaque colour.
 * @param v (u32) 0xRRGGBB
 * @return (Color)
 */
static Color rgb(u32 v) {
    return (Color){(f32)(v >> 16 & 255) / 255, (f32)(v >> 8 & 255) / 255, (f32)(v & 255) / 255, 1};
}

/**
 * Draw the application icon, size by size points: an orbit with a body crossing its gap.
 * @param c (Canvas*)
 * @param size (f32)
 * @return (void)
 */
void ui_app_icon(Canvas* c, f32 size) {
    canvas_save(c);
    mirror_upright(c, (Rect){0, 0, size, size});
    canvas_concat(c, (Mat){size / 1024, 0, 0, size / 1024, 0, 0});
    Rect plate = {100, 100, 824, 824};
    Path p     = {0};
    path_rrect(&p, plate, ROUND(186));
    canvas_draw_shadow(c, (Rect){100, 112, 824, 824}, ROUND(186), 14, (Color){0, 0, 0, .3f}, NULL,
                       false);
    GradStop bg[] = {{0, rgb(0x27304a)}, {1, rgb(0x141a2c)}};
    Paint q       = {.kind   = PAINT_LINEAR,
                     .p0     = {0, 100},
                     .p1     = {0, 924},
                     .stops  = bg,
                     .nstops = 2,
                     .xf     = MAT_ID};
    canvas_fill_path(c, &p, false, &q);
    path_free(&p);
    Path edge = {0};
    path_rrect(&edge, plate, ROUND(186));
    path_rrect(&edge, (Rect){104, 104, 816, 816}, ROUND(182));
    q = paint_color((Color){1, 1, 1, .12f});
    canvas_fill_path(c, &edge, true, &q);
    path_free(&edge);
    GradStop ring[] = {{0, rgb(0xffffff)}, {1, rgb(0xd5dae6)}};
    Path r          = {0};
    path_arc(&r, 500, 512, 226, 226, 0, .74f, TAU - .74f, false);
    q = (Paint){.kind   = PAINT_LINEAR,
                .p0     = {0, 230},
                .p1     = {0, 800},
                .stops  = ring,
                .nstops = 2,
                .xf     = MAT_ID};
    canvas_stroke_path(c, &r, &(Stroke){.width = 104, .miter = 4, .cap = CAP_ROUND}, &q);
    path_free(&r);
    Path d = {0};
    path_arc(&d, 726, 512, 66, 66, 0, 0, TAU, false);
    path_close(&d);
    q = paint_color(rgb(0xff7a45));
    canvas_fill_path(c, &d, false, &q);
    path_free(&d);
    canvas_restore(c);
}
