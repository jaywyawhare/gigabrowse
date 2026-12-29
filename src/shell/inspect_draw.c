#include "inspect.h"
#include "kit.h"
#include "words.h"
#include "mirror.h"
#include <stdio.h>

const TextStyle T_PANE = {12.5f, 500, false}, T_NOTE = {12, 400, false};

/**
 * Return the color of a tone.
 * @param t (const Theme*)
 * @param tone (int) Ink
 * @return (Color)
 */
Color inspect_ink(const Theme* t, int tone) {
    return tone == INK_DIM     ? t->dim
           : tone == INK_NAME  ? t->link
           : tone == INK_VALUE ? t->ok
           : tone == INK_BAD   ? t->bad
                               : t->text;
}

/**
 * Draw the triangle of a row that can be opened.
 * @param c (Canvas*)
 * @param x (f32) its middle
 * @param y (f32)
 * @param open (bool)
 * @param col (Color)
 * @return (void)
 */
static void paint_fold(Canvas* c, f32 x, f32 y, bool open, Color col) {
    Path p        = {0};
    const Paint k = paint_color(col);
    const f32 a = 3.5f, b = 2.5f;
    if (open) {
        path_move(&p, x - a, y - b + .5f);
        path_line(&p, x + a, y - b + .5f);
        path_line(&p, x, y + b + 1);
    } else {
        path_move(&p, x - b + .5f, y - a);
        path_line(&p, x + b + 1, y);
        path_line(&p, x - b + .5f, y + a);
    }
    path_close(&p);
    canvas_fill_path(c, &p, false, &k);
    path_free(&p);
}

/**
 * Draw the box that switches a declaration off.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param q (Rect)
 * @param on (bool)
 * @param near (bool) also when it is checked
 * @return (void)
 */
static void paint_box(Win* w, Canvas* c, const Theme* t, Rect q, bool on, bool near) {
    if (on && !near)
        return;
    ui_rrect(c, q, 2, on ? t->accent : t->faint);
    if (!on)
        ui_rrect(c, (Rect){q.x + 1, q.y + 1, q.w - 2, q.h - 2}, 1.5f, t->card);
}

/**
 * Return the font of a row.
 * @param r (const IRow*)
 * @return (TextStyle)
 */
static TextStyle style_of_row(const IRow* r) {
    return r->kind == IR_HEAD || r->kind == IR_SCRIPT || r->kind == IR_FRAME || r->plain ? T_NOTE
                                                                                         : T_CODE;
}

/**
 * Return the width of the text at the right of a row.
 * @param r (const IRow*)
 * @param wide (f32) of the row
 * @return (f32)
 */
f32 inspect_end_width(const IRow* r, f32 wide) {
    return r->end.n ? MIN(ui_text_w(r->end, T_NOTE), wide * .45f) : 0;
}

/**
 * Return where the color of a row is.
 * @param r (const IRow*)
 * @param q (Rect) the row
 * @return (Rect) empty: it has none
 */
Rect inspect_color_at(const IRow* r, Rect q) {
    f32 x = q.x + PAD + 8 + r->indent;
    if (!r->colored)
        return (Rect){0};
    for (int i = 0; i + 1 < r->nruns; i++)
        x += ui_text_w(r->run[i].s, style_of_row(r));
    return (Rect){x - 2, q.y, 14, q.h};
}

/**
 * Draw the texts of a row one after the other.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (const IRow*)
 * @param q (Rect) the row
 * @return (void)
 */
static void paint_runs(Win* w, Canvas* c, const Theme* t, const IRow* r, Rect q) {
    const TextStyle st = style_of_row(r);
    f32 x = q.x + PAD + 8 + r->indent, end = q.x + q.w - PAD;
    if (r->end.n) {
        const f32 wide = inspect_end_width(r, q.w);
        ui_text(c, (Rect){end - wide, q.y, wide, q.h}, r->end, T_NOTE, r->link ? t->link : t->dim,
                TX_RIGHT);
        end -= wide + 12;
    }
    if (r->fold >= 0)
        paint_fold(c, x - 9, q.y + q.h / 2, r->fold, t->dim);
    if (r->box >= 0)
        paint_box(w, c, t, (Rect){x - 15, q.y + q.h / 2 - 4.5f, 9, 9}, r->box,
                  r->boxed || (w->hover.kind == H_INSPECT && in(q, w->mx, w->my)));
    if (r->mark && r->fold < 0)
        ui_text(c, (Rect){q.x + 5, q.y, 12, q.h},
                r->mark == '>' ? S("\xE2\x80\xBA") : S("\xE2\x80\xB9"), T_CODE, t->faint, TX_CLIP);
    for (int i = 0; i < r->nruns && x < end; i++) {
        if (r->colored && i == r->nruns - 1) {
            const Rect k = {x, q.y + q.h / 2 - 5, 10, 10};
            ui_rrect(c, k, 2, r->color);
            ui_border(c, k, 2, 1 / w->dpr, t->faint);
            x += 15;
        }
        const f32 wide = ui_text(c, (Rect){x, q.y, end - x, q.h}, r->run[i].s, st,
                                 inspect_ink(t, r->run[i].tone), TX_FADE);
        const Paint k  = paint_color(t->dim);
        if (r->run[i].struck)
            canvas_fill_rect(c, (Rect){x, q.y + q.h / 2, MIN(wide, end - x), 1 / w->dpr}, &k);
        x += wide;
    }
}

/**
 * Draw the rows of a list that can be seen.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (const Inspect*)
 * @param l (const IList*)
 * @return (void)
 */
static void paint_list(Win* w, Canvas* c, const Theme* t, const Inspect* v, const IList* l) {
    if (rect_empty(l->r))
        return;
    const int first = (int)(l->scroll / LIST_ROW), last = first + (int)(l->r.h / LIST_ROW) + 2;
    const InspectPanel* panel = inspect_panel(v->pane);
    canvas_save(c);
    canvas_clip_rect(c, l->r);
    for (int i = MAX(0, first); i < MIN(last, (int)l->rows.n); i++) {
        const IRow* r    = &l->rows.p[i];
        const Rect q     = {l->r.x, l->r.y + 4 + (f32)i * LIST_ROW - l->scroll, l->r.w, LIST_ROW};
        const Paint line = paint_color(col_a(t->line, .6f));
        if (i == l->sel)
            ui_rrect(c, (Rect){q.x + 4, q.y, q.w - 8, q.h}, 5,
                     col_a(t->accent, w->focus == FOCUS_INSPECT ? .22f : .12f));
        else if (r->tone == INK_BAD || r->tone == INK_WARN)
            ui_rrect(c, q, 0,
                     r->tone == INK_BAD ? col_a(t->bad, .10f) : col_a(col_hex(0xd9a400), .13f));
        else if (r->kind != IR_NOTE && r->kind != IR_HEAD && w->hover.kind == H_INSPECT &&
                 in(q, w->mx, w->my))
            ui_rrect(c, (Rect){q.x + 4, q.y, q.w - 8, q.h}, 5, t->hover);
        if (i && (r->top || r->kind == IR_HEAD || r->kind == IR_STYLE) &&
            (r->nruns == 1 || r->top) && r->indent == 0)
            canvas_fill_rect(c, (Rect){q.x, q.y, q.w, 1 / w->dpr}, &line);
        if (!panel->paint_row || !panel->paint_row(c, t, v, r, q))
            paint_runs(w, c, t, r, q);
    }
    const f32 all = (f32)l->rows.n * LIST_ROW + 8;
    if (all > l->r.h) {
        const f32 h = MAX(24, l->r.h * l->r.h / all);
        const f32 y = (l->r.h - h) * l->scroll / (all - l->r.h);
        ui_rrect(c, (Rect){l->r.x + l->r.w - 7, l->r.y + y, 4, h}, 2, col_a(t->text, .18f));
    }
    canvas_restore(c);
}

/**
 * Draw a button with a word.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int) IControl
 * @param s (Str)
 * @param on (bool) it is the one that is chosen
 * @return (void)
 */
static void word(Win* w, Canvas* c, const Theme* t, int i, Str s, bool on) {
    const Rect r = inspect_rect(w, i);
    if (rect_empty(r))
        return;
    if (on)
        ui_rrect(c, r, 6, chosen_color(t, false));
    else
        paint_hot(w, c, t, r, 6, H_INSPECT, i);
    ui_text(c, r, s, T_PANE, on ? t->text : t->dim, TX_CENTER);
}

/**
 * Draw a field with its ground.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int) IControl
 * @param f (TextField*)
 * @param hint (const char*)
 * @param now (f64)
 * @return (void)
 */
static void paint_input(Win* w, Canvas* c, const Theme* t, int i, TextField* f, const char* hint,
                        f64 now) {
    const Rect r = inspect_rect(w, i);
    if (rect_empty(r))
        return;
    const bool on = inspect_field(w) == f;
    if (i != IN_LINE) {
        ui_rrect(c, r, 6, i == IN_EDIT ? t->card : t->field);
        ui_border(c, r, 6, 1 / w->dpr, on ? col_a(t->accent, .7f) : t->field_edge);
    }
    const f32 in_ = i == IN_LINE ? 20 : 8;
    paint_text_field(w, c, t, f, (Rect){r.x + in_, r.y, r.w - in_ - 8, r.h}, on, hint, now);
}

/**
 * Draw the sign for where the tools are: a window with a line in it.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect) the button
 * @return (void)
 */
static void paint_place(Win* w, Canvas* c, const Theme* t, Rect r) {
    const Rect o      = {r.x + 7, r.y + 7, 14, 12};
    const Paint in_   = paint_color(t->text);
    const bool beside = inspect_beside(w);
    ui_border(c, o, 2.5f, 1.2f, t->text);
    canvas_fill_rect(
        c, beside ? (Rect){o.x + 8.5f, o.y, 1.2f, o.h} : (Rect){o.x, o.y + 7, o.w, 1.2f}, &in_);
}

/**
 * Draw the bar with the panes.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (Inspect*)
 * @param now (f64)
 * @return (void)
 */
static void paint_bar(Win* w, Canvas* c, const Theme* t, Inspect* v, f64 now) {
    const Rect pick = v->ctl[IN_PICK], shut = v->ctl[IN_CLOSE], more = v->ctl[IN_MORE],
               place          = v->ctl[IN_PLACE];
    const InspectPanel* panel = inspect_panel(v->pane);
    const bool on             = inspect_page_win(v) && dev_overlay_covers(inspect_page_win(v));
    if (on || hot(w, H_INSPECT, IN_PICK))
        ui_rrect(c, pick, 6, on ? col_a(t->accent, .22f) : t->hover);
    ui_icon(c, IC_ARROW_UPLEFT, pick.x + 14, pick.y + 13, 14, on ? t->link : t->text);
    for (int i = 0; i < INSPECT__N; i++)
        if (inspect_panel(i))
            word(w, c, t, IN_PANE + i, str_c(inspect_panel(i)->name), i == v->pane);
    const Rect log = v->ctl[IN_PANE + INSPECT_CONSOLE];
    if (v->errors && !rect_empty(log))
        ui_rrect(c, (Rect){log.x + log.w - 8, log.y + 4, 5, 5}, 2.5f, t->bad);
    if (!rect_empty(more)) {
        paint_hot(w, c, t, more, 6, H_INSPECT, IN_MORE);
        ui_icon(c, IC_MORE, more.x + 14, more.y + 13, 14, t->text);
    }
    word(w, c, t, IN_CLEAR, S("Clear"), false);
    const bool finds = panel->seek && panel->seek(v, false);
    paint_input(w, c, t, IN_FILTER, &v->filter, finds ? panel->find : "Filter", now);
    if (finds && v->sought && *v->sought && str_eq(str_c(v->sought), buf_str(&v->filter.text))) {
        char of[40];
        const Rect r = v->ctl[IN_FILTER];
        snprintf(of, sizeof of, v->finds ? tr("%d of %d") : tr("None"), v->find + 1, v->finds);
        const f32 wide = ui_text_w(str_c(of), T_NOTE) + 12;
        ui_rrect(c, (Rect){r.x + r.w - wide - 2, r.y + 2, wide, r.h - 4}, 5, t->field);
        ui_text(c, (Rect){r.x + r.w - wide, r.y, wide - 6, r.h}, str_c(of), T_NOTE, t->dim,
                TX_RIGHT);
    }
    if (!rect_empty(place)) {
        paint_hot(w, c, t, place, 6, H_INSPECT, IN_PLACE);
        paint_place(w, c, t, place);
    }
    paint_hot(w, c, t, shut, 6, H_INSPECT, IN_CLOSE);
    ui_icon(c, IC_CLOSE, shut.x + 14, shut.y + 13, 13, t->text);
}

/**
 * Draw the tools.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param now (f64)
 * @return (void)
 */
void inspect_paint(Win* w, Canvas* c, const Theme* t, f64 now) {
    Inspect* v = inspect_of(w);
    if (!v || rect_empty(v->box))
        return;
    if (v->stale)
        inspect_rows_anew(w, v);
    const InspectPanel* panel = inspect_panel(v->pane);
    const f32 px = 1 / w->dpr, rad = win_side(w) && !v->host ? 9 : 0, top = v->box.y + BAR;
    const Paint line = paint_color(t->line);
    const f32 edge   = v->box.x + (canvas_transform(c).a < 0 ? v->box.w - px : 0);
    canvas_save(c);
    mirror_upright(c, v->box);
    ui_rrect(c, v->box, rad, t->card);
    if (rad > 0)
        ui_border(c, v->box, rad, px, t->card_edge);
    else if (inspect_beside(w))
        canvas_fill_rect(c, (Rect){edge, v->box.y, px, v->box.h}, &line);
    else
        canvas_fill_rect(c, (Rect){v->box.x, v->box.y, v->box.w, px}, &line);
    paint_bar(w, c, t, v, now);
    canvas_fill_rect(c, (Rect){v->box.x, top - px, v->box.w, px}, &line);
    if (panel->paint)
        panel->paint(w, c, t, v);
    paint_list(w, c, t, v, &v->left);
    if (v->right.r.w > 0) {
        const Rect s = v->sides;
        if (v->right.r.y > v->left.r.y + v->left.r.h - 1)
            canvas_fill_rect(c, (Rect){s.x, v->right_top, s.w, px}, &line);
        else {
            canvas_fill_rect(c, (Rect){v->right.r.x, s.y, px, s.h}, &line);
            if (v->code.w > 0)
                canvas_fill_rect(c, (Rect){v->left.r.x + v->left.r.w, s.y, px, s.h}, &line);
        }
        paint_list(w, c, t, v, &v->right);
    }
    for (int i = 0; i < v->ntools; i++)
        word(w, c, t, IN_TOOL + i, str_c(v->tools[i].name), v->tools[i].on);
    if (panel->line) {
        const Rect r = v->ctl[IN_LINE];
        canvas_fill_rect(c, (Rect){r.x, r.y, r.w, px}, &line);
        ui_text(c, (Rect){r.x + 7, r.y, 12, r.h}, S("\xE2\x80\xBA"), T_CODE, t->link, TX_CLIP);
        paint_input(w, c, t, IN_LINE, &v->line, "JavaScript", now);
    }
    paint_input(w, c, t, IN_EDIT, &v->edit, "", now);
    ipick_paint(w, c, t, v);
    canvas_restore(c);
}
