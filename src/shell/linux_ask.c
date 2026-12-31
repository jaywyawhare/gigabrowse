#include "kit.h"
#include "linux_app.h"
#include "vault.h"
#include "mirror.h"
#include <stdio.h>

#define ROW_H (app.touch ? 44.f : 28.f)
#define LINE_GAP 9.f
#define MENU_PAD 6.f
#define ICON_W 26.f
#define DIALOG_W 420.f
#define TEXT_ROW 19.f
#define LINES_MAX 40
#define SHADOW 26.f

static const TextStyle T_HEADING = {15, 600, false};

typedef enum { POP_NONE, POP_MENU, POP_DIALOG, POP_OTHER } PopKind;

typedef enum { ON_NONE = -1, ON_YES, ON_NO, ON_FIELD, ON_SECRET, ON_CHECK } DialogPart;

static const char* const more = "Don\xE2\x80\x99t let this page open more dialogs";

static struct {
    PopKind kind;
    Win* w;
    int answer;
    f64 opened;
    f32 x, y;
    Rect r;
    const MenuItem* items;
    int n, sel;
    f32 scroll, tall;
    int asks;
    const char* heading;
    VEC(Str) lines;
    TextField field, secret;
    bool checks, checked;
    bool (*done)(void);
    int focus, hot;
    Rect part[ON_CHECK + 1];
} pop;

/**
 * Tell whether a menu or a dialog is open.
 * @return (bool)
 */
bool ask_open(void) { return pop.kind != POP_NONE; }

/**
 * Tell whether a context menu is open.
 * @return (bool)
 */
bool plat_menu_open(void) { return pop.kind == POP_MENU; }

/**
 * Tell whether the menu or dialog that is open belongs to a window.
 * @param w (const Win*)
 * @return (bool)
 */
bool ask_on(const Win* w) { return pop.kind && pop.w == w; }

/**
 * Tell whether a dialog waits for text.
 * @param secret (bool*) whether that is a password
 * @return (bool)
 */
bool ask_types(bool* secret) {
    *secret = pop.focus == ON_SECRET;
    return pop.kind == POP_DIALOG && (pop.focus == ON_FIELD || pop.focus == ON_SECRET);
}

/**
 * Have the place of the menu or the dialog drawn again.
 * @return (void)
 */
static void redraw(void) {
    if (pop.w)
        app_damage(pop.w,
                   pop.kind == POP_MENU ? grow(pop.r, SHADOW) : (Rect){0, 0, pop.w->w, pop.w->h});
}

/**
 * Close it with an answer.
 * @param answer (int)
 * @return (void)
 */
static void finish(int answer) {
    Win* w = pop.w;
    if (!pop.kind)
        return;
    redraw();
    pop.answer = answer;
    pop.kind   = POP_NONE;
    if (w)
        plat_ax_changed(w);
}

/**
 * Close what is open as if the user had said no.
 * @return (void)
 */
void ask_cancel(void) { finish(0); }

/**
 * Return the field that has the keyboard.
 * @return (TextField*) or NULL
 */
static TextField* typed(void) {
    return pop.focus == ON_FIELD ? &pop.field : pop.focus == ON_SECRET ? &pop.secret : NULL;
}

/**
 * Wait until the user has answered, with pages standing still.
 * @param w (Win*)
 * @param kind (PopKind)
 * @return (int)
 */
static int ask(Win* w, PopKind kind) {
    pop.kind   = kind;
    pop.w      = w;
    pop.answer = 0;
    pop.opened = now_ms();
    int blink  = 0;
    KEEP_APP;
    app.in_page++;
    redraw();
    plat_ax_changed(w);
    while (pop.kind && !app_ending() && !(pop.done && pop.done())) {
        TextField* f = kind == POP_DIALOG ? typed() : NULL;
        int phase    = f ? (int)(fmod(now_ms() - f->blink0, 1060) / 530) : 0;
        if (phase != blink)
            app_damage(w, mirror_rect_in(pop.r, pop.part[pop.focus]));
        blink = phase;
        app_round();
    }
    app_enter(kept_app);
    app.in_page--;
    pop.kind = POP_NONE;
    pop.w    = NULL;
    plat_ax_changed(w);
    plat_wake();
    return pop.answer;
}

/**
 * Wait for a dialog that another program shows; the window takes no input meanwhile.
 * @param w (Win*)
 * @param done (bool (*)(void)) tells whether it has been answered
 * @return (void)
 */
void ask_wait(Win* w, bool (*done)(void)) {
    if (pop.kind || !w->plat)
        return;
    pop.done = done;
    ask(w, POP_OTHER);
    pop.done = NULL;
}

/**
 * Split the title of an item into its text and its shortcut, which follows a tab.
 * @param it (const MenuItem*)
 * @param keys (Str*)
 * @return (Str)
 */
static Str item_text(const MenuItem* it, Str* keys) {
    Str s         = str_cut(str_c(it->title), 160);
    ptrdiff_t tab = str_find_ch(s, '\t');
    *keys         = tab < 0 ? S("") : str_sub(s, (size_t)tab + 1, s.n);
    return tab < 0 ? s : str_sub(s, 0, (size_t)tab);
}

/**
 * Return how tall an item is.
 * @param i (int)
 * @return (f32)
 */
static f32 item_h(int i) { return pop.items[i].title ? ROW_H : LINE_GAP; }

/**
 * Place the menu where it was asked for, inside the window; one that is too tall scrolls.
 * @return (void)
 */
static void layout_menu(void) {
    Win* w    = pop.w;
    f32 width = 150;
    pop.tall  = 0;
    for (int i = 0; i < pop.n; i++) {
        Str keys;
        pop.tall += item_h(i);
        if (!pop.items[i].title)
            continue;
        f32 text = ui_text_w(item_text(&pop.items[i], &keys), T_BODY);
        width    = MAX(width, text + (keys.n ? 28 + ui_text_w(keys, T_SMALL) : 0));
    }
    width      = MIN(width + ICON_W + 24, MIN(440, w->w - 8));
    f32 height = MIN(pop.tall + 2 * MENU_PAD, w->h - 8);
    f32 x      = mirror_menu_x(pop.x, width, w->w);
    f32 y      = pop.y + height > w->h - 4 ? w->h - 4 - height : pop.y;
    pop.r      = (Rect){snap(x, w->dpr), snap(MAX(4, y), w->dpr), width, height};
    pop.scroll = CLAMP(pop.scroll, 0, MAX(0, pop.tall + 2 * MENU_PAD - height));
}

/**
 * Return the row of an item in the window.
 * @param i (int)
 * @return (Rect)
 */
static Rect item_rect(int i) {
    f32 y = pop.r.y + MENU_PAD - pop.scroll;
    for (int k = 0; k < i; k++)
        y += item_h(k);
    return (Rect){pop.r.x + 5, y, pop.r.w - 10, item_h(i)};
}

/**
 * Return the item at a point that can be chosen.
 * @param x (f32)
 * @param y (f32)
 * @return (int) -1 for none
 */
static int item_at(f32 x, f32 y) {
    for (int i = 0; i < pop.n && in(pop.r, x, y); i++)
        if (in(item_rect(i), x, y))
            return pop.items[i].title && !pop.items[i].disabled ? i : -1;
    return -1;
}

/**
 * Tell a screen reader what is drawn here, which is no object of its own to it.
 * @param first (Str)
 * @param then (Str)
 * @return (void)
 */
static void say(Str first, Str then) {
    Buf b = {0};
    buf_puts(&b, first);
    if (first.n && then.n)
        buf_puts(&b, S(". "));
    buf_puts(&b, then);
    buf_putc(&b, 0);
    plat_ax_say(pop.w, b.p);
    buf_free(&b);
}

/**
 * Light another item, and scroll to it.
 * @param i (int)
 * @param follow (bool)
 * @return (void)
 */
static void light(int i, bool follow) {
    if (i == pop.sel)
        return;
    pop.sel = i;
    if (i >= 0) {
        Str keys, title = item_text(&pop.items[i], &keys);
        say(title, S(""));
    }
    if (pop.w)
        plat_ax_changed(pop.w);
    if (i >= 0 && follow) {
        Rect r = item_rect(i);
        pop.scroll += MIN(0, r.y - pop.r.y - MENU_PAD);
        pop.scroll += MAX(0, r.y + r.h - (pop.r.y + pop.r.h - MENU_PAD));
        layout_menu();
    }
    redraw();
}

/**
 * Go to the next item that can be chosen.
 * @param from (int)
 * @param by (int) 1 or -1
 * @return (void)
 */
static void step_item(int from, int by) {
    for (int i = 0, at = from; i < pop.n; i++) {
        at = (at + by + pop.n) % pop.n;
        if (pop.items[at].title && !pop.items[at].disabled) {
            light(at, true);
            return;
        }
    }
}

/**
 * Do what a key does in a menu: arrows, Return, Escape, or the first letter of an item.
 * @param k (const KeyIn*)
 * @return (void)
 */
static void menu_key(const KeyIn* k) {
    const int vk = mirror_key(k->vk);
    if (k->vk == 125 || k->vk == 48)
        step_item(pop.sel < 0 ? pop.n - 1 : pop.sel, k->m.shift && k->vk == 48 ? -1 : 1);
    else if (k->vk == 126)
        step_item(pop.sel < 0 ? 0 : pop.sel, -1);
    else if (k->vk == 115)
        step_item(pop.n - 1, 1);
    else if (k->vk == 119)
        step_item(0, -1);
    else if (k->vk == 53 || k->vk == 109 || vk == 123)
        finish(0);
    else if ((k->vk == 36 || k->vk == 76 || k->vk == 49) && pop.sel >= 0)
        finish(pop.items[pop.sel].id);
    else if (k->plain.n == 1)
        for (int i = 1; i <= pop.n; i++) {
            int at = (MAX(pop.sel, 0) + i) % pop.n;
            if (pop.items[at].title && !pop.items[at].disabled &&
                ch_lower(pop.items[at].title[0]) == ch_lower(k->plain.p[0])) {
                light(at, true);
                return;
            }
        }
}

/**
 * Draw the menu.
 * @param c (Canvas*) window points
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_menu(Canvas* c, const Theme* t) {
    layout_menu();
    paint_card(c, t, pop.r, 9, 1 / pop.w->dpr);
    canvas_save(c);
    canvas_clip_rect(c, grow(pop.r, -1));
    mirror_canvas_in(c, pop.r);
    for (int i = 0; i < pop.n; i++) {
        const MenuItem* it = &pop.items[i];
        Rect r             = item_rect(i);
        if (r.y + r.h < pop.r.y || r.y > pop.r.y + pop.r.h)
            continue;
        if (!it->title) {
            Paint line = paint_color(t->card_edge);
            canvas_fill_rect(
                c, (Rect){r.x + 7, snap(r.y + r.h / 2, pop.w->dpr), r.w - 14, 1 / pop.w->dpr},
                &line);
            continue;
        }
        bool on = i == pop.sel;
        if (on)
            ui_rrect(c, r, 6, t->fill);
        Color ink = on ? t->on_accent : it->disabled ? t->faint : t->text;
        if (it->checked)
            ui_icon(c, IC_CHECK, r.x + 13, r.y + r.h / 2, 12, ink);
        Str keys, text = item_text(it, &keys);
        f32 kw = keys.n ? ui_text_w(keys, T_SMALL) + 12 : 0;
        ui_text(c, (Rect){r.x + ICON_W, r.y, r.w - ICON_W - 8 - kw, r.h}, text, T_BODY, ink, 0);
        if (keys.n)
            ui_text(c, (Rect){r.x + r.w - kw - 2, r.y, kw - 6, r.h}, keys, T_SMALL,
                    on ? t->on_dim : t->dim, TX_RIGHT);
    }
    canvas_restore(c);
}

/**
 * Show a menu and wait for a choice.
 * @param w (Win*)
 * @param x (f32) window points
 * @param y (f32)
 * @param items (const MenuItem*)
 * @param n (int)
 * @return (int) the id of the chosen item, 0 for none
 */
int ask_menu(Win* w, f32 x, f32 y, const MenuItem* items, int n) {
    if (pop.kind || !w->plat || n <= 0)
        return 0;
    pop.items  = items;
    pop.n      = n;
    pop.sel    = -1;
    pop.scroll = 0;
    pop.x      = mirror_x(w, x);
    pop.y      = y;
    pop.w      = w;
    pop.asks   = 0;
    layout_menu();
    plat_cursor(w, CUR_DEFAULT);
    int r = ask(w, POP_MENU);
    if (!w->closing)
        w->cursor = -1;
    pop.items = NULL;
    return r;
}

/**
 * Break the message of a dialog into lines.
 * @param msg (Str)
 * @param width (f32)
 * @return (void)
 */
static void break_lines(Str msg, f32 width) {
    pop.lines.n = 0;
    while (msg.n && pop.lines.n < LINES_MAX) {
        ptrdiff_t nl = str_find_ch(msg, '\n');
        Str para     = nl < 0 ? msg : str_sub(msg, 0, (size_t)nl);
        size_t cut   = para.n;
        if (ui_text_w(str_cut(para, 600), T_BODY) > width) {
            size_t fits = ui_text_at(str_cut(para, 600), T_BODY, width);
            while (fits > 1 && ui_text_x(para, T_BODY, (u32)fits) > width)
                fits = str_cut(para, fits - 1).n;
            cut = MAX(fits, 1);
            for (size_t i = cut; i > cut / 2; i--)
                if (para.p[i - 1] == ' ') {
                    cut = i;
                    break;
                }
        }
        vec_push(&pop.lines, str_sub(para, 0, cut));
        msg = str_sub(msg, cut + (cut == para.n && nl >= 0), msg.n);
    }
}

/**
 * Return the text on a button.
 * @param part (int) ON_YES or ON_NO
 * @return (const char*)
 */
static const char* button_text(int part) { return dialog_title(pop.asks, part == ON_YES); }

/**
 * Place the dialog and its parts.
 * @return (void)
 */
static void layout_dialog(void) {
    Win* w    = pop.w;
    f32 width = MIN(DIALOG_W, w->w - 24), inner = width - 48;
    int fit    = MAX(1, (int)((w->h - 230) / TEXT_ROW));
    f32 text   = (f32)MIN((int)pop.lines.n, fit) * TEXT_ROW;
    int fields = pop.asks == 4 ? 2 : pop.asks == 2;
    f32 height = 24 + 24 + 8 + text + 46.f * (f32)fields + (pop.checks ? 32 : 0) + 20 + 32 + 20;
    pop.r = (Rect){snap((w->w - width) / 2, w->dpr), snap(MAX(8, (w->h - height) * .38f), w->dpr),
                   width, height};
    f32 x = pop.r.x + 24, y = pop.r.y + 56 + text;
    memset(pop.part, 0, sizeof pop.part);
    for (int i = 0; i < fields; i++) {
        pop.part[ON_FIELD + i] = (Rect){x, y + 12, inner, 34};
        y += 46;
    }
    if (pop.checks) {
        pop.part[ON_CHECK] = (Rect){x, y + 10, inner, 22};
        y += 32;
    }
    f32 right = pop.r.x + width - 24;
    for (int i = ON_YES; i <= (pop.asks ? ON_NO : ON_YES); i++) {
        f32 wide    = ceilf(MAX(92, ui_text_w(str_c(button_text(i)), T_BOLD) + 28));
        pop.part[i] = (Rect){right - wide, y + 20, wide, 32};
        right -= wide + 10;
    }
}

/**
 * Return how many characters are before a place in a text.
 * @param s (Str)
 * @param at (u32)
 * @return (u32)
 */
static u32 count_before(Str s, u32 at) {
    u32 n = 0;
    for (u32 i = 0; i < at && i < s.n; i++)
        n += ((u8)s.p[i] & 0xC0) != 0x80;
    return n;
}

/**
 * Return the place in a text after a number of characters.
 * @param s (Str)
 * @param n (u32)
 * @return (u32)
 */
static u32 place_after(Str s, u32 n) {
    u32 at = 0;
    while (at < s.n && count_before(s, at + 1) <= n)
        at++;
    return at;
}

/**
 * Make a field with a dot for every character of another.
 * @param f (const TextField*)
 * @return (TextField) free it with field_free
 */
static TextField dotted(const TextField* f) {
    Str s         = buf_str(&f->text);
    TextField out = {.caret  = 3 * count_before(s, f->caret),
                     .anchor = 3 * count_before(s, f->anchor),
                     .scroll = f->scroll,
                     .blink0 = f->blink0};
    for (u32 n = count_before(s, (u32)s.n); n; n--)
        buf_puts(&out.text, S("\xE2\x80\xA2"));
    return out;
}

/**
 * Return where the text of a field of the dialog is in the layout.
 * @param part (int) ON_FIELD or ON_SECRET
 * @return (Rect)
 */
static Rect input_text(int part) {
    const Rect r = pop.part[part];
    return (Rect){r.x + 10, r.y, r.w - 20, r.h};
}

/**
 * Draw a field of the dialog.
 * @param c (Canvas*) window points
 * @param t (const Theme*)
 * @param part (int) ON_FIELD or ON_SECRET
 * @return (void)
 */
static void paint_input(Canvas* c, const Theme* t, int part) {
    Rect r = pop.part[part], text = input_text(part);
    bool on = pop.focus == part;
    ui_rrect(c, r, 7, t->field_hot);
    ui_border(c, r, 7, on ? 2 : 1, on ? t->accent : t->field_edge);
    if (part == ON_FIELD) {
        paint_text_field(pop.w, c, t, &pop.field, text, on, pop.asks == 4 ? "Name" : "", now_ms());
        return;
    }
    TextField dots = dotted(&pop.secret);
    paint_text_field(pop.w, c, t, &dots, text, on, "Password", now_ms());
    pop.secret.scroll = dots.scroll;
    field_free(&dots);
}

/**
 * Draw the dialog, with the window dimmed behind it.
 * @param c (Canvas*) window points
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_dialog(Canvas* c, const Theme* t) {
    Win* w    = pop.w;
    Paint dim = paint_color((Color){0, 0, 0, t->dark ? .45f : .28f});
    layout_dialog();
    canvas_fill_rect(c, (Rect){0, 0, w->w, w->h}, &dim);
    paint_card(c, t, pop.r, 13, 1 / w->dpr);
    canvas_save(c);
    mirror_canvas_in(c, pop.r);
    f32 x = pop.r.x + 24, y = pop.r.y + 24, inner = pop.r.w - 48;
    ui_text(c, (Rect){x, y, inner, 24}, str_c(pop.heading), T_HEADING, t->text, 0);
    y += 32;
    for (size_t i = 0; i < pop.lines.n && y + TEXT_ROW <= pop.part[ON_YES].y; i++) {
        ui_text(c, (Rect){x, y, inner + 4, TEXT_ROW}, pop.lines.p[i], T_BODY, t->dim, TX_CLIP);
        y += TEXT_ROW;
    }
    if (pop.asks == 2 || pop.asks == 4)
        paint_input(c, t, ON_FIELD);
    if (pop.asks == 4)
        paint_input(c, t, ON_SECRET);
    if (pop.checks) {
        Rect r = pop.part[ON_CHECK], box = {r.x, r.y + 3, 16, 16};
        ui_rrect(c, box, 4, pop.checked ? t->fill : t->field);
        ui_border(c, box, 4, pop.focus == ON_CHECK ? 2 : 1,
                  pop.focus == ON_CHECK ? t->accent : t->line);
        if (pop.checked)
            ui_icon(c, IC_CHECK, box.x + 8, box.y + 8, 11, t->on_accent);
        ui_text(c, (Rect){r.x + 25, r.y, r.w - 25, r.h}, str_c(more), T_BODY, t->text, 0);
    }
    for (int i = ON_YES; i <= (pop.asks ? ON_NO : ON_YES); i++) {
        Rect r    = pop.part[i];
        bool main = i == ON_YES;
        if (main)
            ui_rrect(c, r, 8, t->fill);
        ui_rrect(c, r, 8,
                 col_a(main ? t->on_accent : t->text, pop.hot == i ? .14f
                                                      : main       ? 0
                                                                   : .07f));
        if (pop.focus == i)
            ui_border(c, grow(r, 3), 11, 2, col_a(t->accent, .55f));
        ui_text(c, r, str_c(button_text(i)), T_BOLD, main ? t->on_accent : t->text, TX_CENTER);
    }
    canvas_restore(c);
}

/**
 * Return the part of the dialog at a point.
 * @param x (f32)
 * @param y (f32)
 * @return (int) a DialogPart
 */
static int part_at(f32 x, f32 y) {
    for (int i = 0; i <= ON_CHECK; i++)
        if (in(pop.part[i], mirror_in(pop.r, x), y))
            return i;
    return ON_NONE;
}

/**
 * Do what a click on a part of the dialog does.
 * @param part (int)
 * @return (void)
 */
static void press_part(int part) {
    if (part == ON_YES || part == ON_NO)
        finish(part == ON_YES);
    else if (part == ON_CHECK)
        pop.checked = !pop.checked;
    redraw();
    if (pop.kind == POP_DIALOG && pop.w)
        plat_ax_changed(pop.w);
}

/**
 * Cut, copy or paste in a field; a password is not copied.
 * @param f (TextField*)
 * @param letter (char)
 * @return (void)
 */
static void field_clip(TextField* f, char letter) {
    Buf b = {0};
    Str s = field_selection(f);
    if (letter == 'v') {
        if (plat_clip_read(&b))
            field_insert(f, buf_str(&b));
    } else if (s.n && f != &pop.secret) {
        plat_clip_write(s);
        if (letter == 'x')
            field_insert(f, S(""));
    }
    buf_free(&b);
}

/**
 * Edit the text of a field with a key; the arrows point as they look in text from right to left.
 * @param f (TextField*)
 * @param k (const KeyIn*)
 * @return (void)
 */
static void field_key(TextField* f, const KeyIn* k) {
    static const struct {
        int vk;
        const char *plain, *ctrl;
    } edits[] = {{123, "moveLeft", "moveWordLeft"},
                 {124, "moveRight", "moveWordRight"},
                 {115, "moveToBeginningOfLine", "moveToBeginningOfLine"},
                 {119, "moveToEndOfLine", "moveToEndOfLine"},
                 {51, "deleteBackward", "deleteWordBackward"},
                 {117, "deleteForward", "deleteWordForward"}};

    char letter = k->plain.n == 1 ? ch_lower(k->plain.p[0]) : 0;
    const bool back =
        f != &pop.secret && ui_text_x(buf_str(&f->text), chrome_field_style(pop.w), 0) > 0;
    const int vk = back ? mirror_key(k->vk) : k->vk;
    for (size_t i = 0; i < ARRAY_LEN(edits); i++)
        if (edits[i].vk == vk) {
            char cmd[64];
            snprintf(cmd, sizeof cmd, "%s%s", k->m.ctrl ? edits[i].ctrl : edits[i].plain,
                     k->m.shift && k->vk > 100 && k->vk != 117 ? "AndModifySelection" : "");
            field_command(f, cmd);
            return;
        }
    if (k->m.ctrl && !k->m.alt) {
        if (letter == 'a')
            field_command(f, "selectAll");
        else if (letter == 'z')
            field_command(f, k->m.shift ? "redo" : "undo");
        else if (letter == 'x' || letter == 'c' || letter == 'v')
            field_clip(f, letter);
    } else if (k->text.n && (u8)k->text.p[0] >= 32 && !k->m.meta)
        field_insert(f, k->text);
}

/**
 * Do what a key does in a dialog.
 * @param k (const KeyIn*)
 * @return (void)
 */
static void dialog_key(const KeyIn* k) {
    redraw();
    if (k->vk == 53)
        finish(0);
    else if (k->vk == 36 || k->vk == 76)
        finish(pop.focus != ON_NO);
    else if (k->vk == 48) {
        static const int order[] = {ON_FIELD, ON_SECRET, ON_CHECK, ON_NO, ON_YES};
        int at = 0, n = ARRAY_LEN(order);
        while (order[at] != pop.focus)
            at++;
        do
            at = (at + (k->m.shift ? n - 1 : 1)) % n;
        while (rect_empty(pop.part[order[at]]));
        pop.focus = order[at];
        if (pop.w)
            plat_ax_changed(pop.w);
    } else if (typed())
        field_key(typed(), k);
    else if (k->vk == 49)
        press_part(pop.focus);
}

/**
 * Ask with an alert, confirm, prompt, leave or login dialog (kind 0 to 4).
 * @param w (Win*)
 * @param kind (int)
 * @param heading (const char*)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @param suppress (bool*)
 * @return (int) 1 for the first button
 */
int ask_dialog(Win* w, int kind, const char* heading, Str msg, Str deflt, Buf* out,
               bool* suppress) {
    if (pop.kind || !w || !w->plat)
        return 0;
    const f32 inner = MIN(DIALOG_W, w->w - 24) - 48;
    Buf all         = {0};
    if (heading && ui_text_w(str_c(heading), T_HEADING) > inner)
        buf_printf(&all, "%s\n\n", heading);
    buf_puts(&all, msg);
    char* text  = str_dupz(buf_str(&all));
    pop.w       = w;
    pop.asks    = kind;
    pop.heading = heading;
    pop.checks  = suppress != NULL;
    pop.checked = false;
    pop.hot     = ON_NONE;
    pop.focus   = kind == 2 || kind == 4 ? ON_FIELD : kind == 3 || kind > 4 ? ON_NO : ON_YES;
    field_set(&pop.field, deflt, true);
    field_set(&pop.secret, S(""), false);
    break_lines(str_n(text, all.n), inner);
    buf_free(&all);
    layout_dialog();
    if (g_screen && !w->key)
        g_screen->state(w->plat, WS_RAISE, true);
    say(str_c(heading ? heading : ""), msg);
    int ok = ask(w, POP_DIALOG);
    if (ok && (kind == 2 || kind == 4) && out)
        buf_puts(out, buf_str(&pop.field.text));
    if (ok && kind == 4 && out)
        buf_printf(out, "\n" STR_FMT, STR_ARG(buf_str(&pop.secret.text)));
    if (suppress)
        *suppress = pop.checked;
    field_free(&pop.field);
    secret_free(&pop.secret.text);
    field_free(&pop.secret);
    pop.lines.n = 0;
    free(text);
    return ok;
}

/**
 * Draw what is open.
 * @param w (Win*)
 * @param c (Canvas*) window points
 * @return (void)
 */
void ask_paint(Win* w, Canvas* c) {
    Theme t = ui_theme(w->dark, true, app.accent);
    if (pop.kind == POP_MENU)
        paint_menu(c, &t);
    else if (pop.kind == POP_DIALOG)
        paint_dialog(c, &t);
}

/**
 * Put the caret of a field of the dialog where the user has pressed.
 * @param part (int) ON_FIELD or ON_SECRET
 * @param x (f32) window points
 * @return (void)
 */
static void press_field(int part, f32 x) {
    pop.focus      = part;
    TextField* f   = typed();
    TextField dots = part == ON_SECRET ? dotted(f) : (TextField){0};
    Str text       = buf_str(part == ON_SECRET ? &dots.text : &f->text);
    TextStyle st   = chrome_field_style(pop.w);
    const Rect box = input_text(part);
    const f32 at   = mirror_in(box, mirror_in(pop.r, x)) - mirror_lead(box, ui_text_w(text, st));
    u32 off        = ui_text_at(text, st, at - box.x + f->scroll);
    if (part == ON_SECRET)
        off = place_after(buf_str(&f->text), off / 3);
    field_select(f, off, off);
    field_free(&dots);
    redraw();
    if (pop.w)
        plat_ax_changed(pop.w);
}

/**
 * Follow the pointer over the open menu.
 * @param mine (bool) it is over the window of the menu
 * @param e (const InEvent*)
 * @return (void)
 */
static void menu_mouse(bool mine, const InEvent* e) {
    const bool moved = fabsf(e->x - pop.x) + fabsf(e->y - pop.y) > 6;
    const int at     = mine ? item_at(e->x, e->y) : -1;
    if (e->kind == IN_MOVE) {
        if (at >= 0 || moved)
            light(at, false);
    } else if (e->down && !(mine && in(pop.r, e->x, e->y)))
        finish(0);
    else if (!e->down && at >= 0 && (moved || now_ms() - pop.opened > 400))
        finish(pop.items[at].id);
}

/**
 * Handle the pointer while a menu or a dialog is open.
 * @param w (Win*) the window it is over
 * @param e (const InEvent*)
 * @return (void)
 */
void ask_mouse(Win* w, const InEvent* e) {
    const bool mine = w == pop.w, soon = pop.asks >= DIALOG_OUTSIDE && now_ms() - pop.opened < 500;
    if (pop.kind == POP_MENU)
        menu_mouse(mine, e);
    if (!mine || pop.kind != POP_DIALOG)
        return;
    const int part   = part_at(e->x, e->y);
    const bool types = part == ON_FIELD || part == ON_SECRET;
    if (e->kind == IN_MOVE) {
        if (part != pop.hot)
            redraw();
        pop.hot = part;
        plat_cursor(w, types ? CUR_TEXT : CUR_DEFAULT);
    } else if (e->down && types)
        press_field(part, e->x);
    else if (!e->down && !types && part != ON_NONE && e->code == 0 && !soon)
        press_part(part);
}

/**
 * Scroll a menu that is too tall.
 * @param dy (f32) points
 * @return (void)
 */
void ask_wheel(f32 dy) {
    if (pop.kind != POP_MENU)
        return;
    pop.scroll += dy;
    layout_menu();
    redraw();
}

/**
 * Take the press of a key.
 * @param k (const KeyIn*)
 * @return (void)
 */
void ask_key(const KeyIn* k) {
    if (pop.kind == POP_MENU)
        menu_key(k);
    else if (pop.kind == POP_DIALOG)
        dialog_key(k);
}

/**
 * Take text of an input method.
 * @param s (Str)
 * @return (void)
 */
void ask_text(Str s) {
    if (pop.kind != POP_DIALOG || !typed())
        return;
    field_insert(typed(), s);
    redraw();
}

/**
 * Press a button of the dialog for a script, list them when text is empty, or fill the field.
 * @param what (const char*) button or field
 * @param text (const char*)
 * @return (bool) false when no dialog is open
 */
bool ask_script_button(const char* what, const char* text) {
    if (pop.kind != POP_DIALOG)
        return false;
    if (!strcmp(what, "field")) {
        bool second = pop.asks == 4 && pop.field.text.n;
        if (pop.asks != 2 && pop.asks != 4)
            printf("field: none\n");
        field_set(second ? &pop.secret : &pop.field, str_c(text), false);
        redraw();
        return true;
    }
    if (!*text) {
        printf("  button %s\n", button_text(ON_YES));
        if (pop.asks)
            printf("  button %s\n", button_text(ON_NO));
        if (pop.checks)
            printf("  button %s\n", more);
    } else if (!strcmp(text, more))
        press_part(ON_CHECK);
    else if (!strcmp(text, button_text(ON_YES)))
        finish(1);
    else if (pop.asks && !strcmp(text, button_text(ON_NO)))
        finish(0);
    return true;
}

/**
 * Choose an item of the open menu for a script, or list its items; it is closed then.
 * @param title (const char*) NULL to list them
 * @return (bool) false when no menu is open
 */
bool ask_script_menu(const char* title) {
    if (pop.kind != POP_MENU)
        return false;
    int answer = 0;
    for (int i = 0; i < pop.n; i++) {
        const MenuItem* it = &pop.items[i];
        Str keys, text = it->title ? item_text(it, &keys) : S("--");
        bool on = it->title && !it->disabled;
        if (!title)
            printf("  item " STR_FMT "%s\n", STR_ARG(text), on ? "" : " (off)");
        else if (on && str_eq(text, str_c(title)))
            answer = it->id;
    }
    finish(answer);
    return true;
}

/**
 * List the parts of the dialog that a screen reader can land on.
 * @param out (int[8])
 * @return (int) how many
 */
static int dialog_parts(int out[8]) {
    int n = 0;
    if (pop.kind == POP_DIALOG)
        layout_dialog();
    if (pop.lines.n)
        out[n++] = AX_MSG;
    for (int i = ON_FIELD; i <= ON_CHECK; i++)
        if (!rect_empty(pop.part[i]))
            out[n++] = i;
    if (!rect_empty(pop.part[ON_NO]))
        out[n++] = ON_NO;
    if (!rect_empty(pop.part[ON_YES]))
        out[n++] = ON_YES;
    return n;
}

/**
 * Return whether a menu or a dialog is open, as a menu or a dialog.
 * @return (int) 1 for a menu, 2 for a dialog, 0 for none
 */
int ask_ax_root(void) { return pop.kind == POP_MENU ? 1 : pop.kind == POP_DIALOG ? 2 : 0; }

/**
 * Count the objects in the open menu or dialog.
 * @return (int)
 */
int ask_ax_count(void) {
    int ids[8];
    return pop.kind == POP_MENU ? pop.n : pop.kind == POP_DIALOG ? dialog_parts(ids) : 0;
}

/**
 * Read one object of the open menu or dialog.
 * @param i (int)
 * @param kind (int*) AX_ITEM and the others
 * @param name (Buf*)
 * @param r (Rect*)
 * @param on (bool*) checked
 * @param focus (bool*)
 * @param enabled (bool*)
 * @return (bool) false when it is gone
 */
bool ask_ax_get(int i, int* kind, Buf* name, Rect* r, bool* on, bool* focus, bool* enabled) {
    int ids[8], part;
    Str keys;
    if (i < 0 || i >= ask_ax_count())
        return false;
    *on = *focus = false;
    *enabled     = true;
    if (pop.kind == POP_MENU) {
        const MenuItem* it = &pop.items[i];
        layout_menu();
        *kind    = it->title ? AX_ITEM : AX_SEP;
        *r       = item_rect(i);
        *enabled = it->title && !it->disabled;
        *on      = it->checked;
        *focus   = i == pop.sel;
        if (it->title)
            buf_puts(name, item_text(it, &keys));
        return true;
    }
    layout_dialog();
    dialog_parts(ids);
    part   = ids[i];
    *focus = part == pop.focus;
    if (part == AX_MSG) {
        *kind = AX_STATIC;
        *r    = (Rect){pop.r.x + 24, pop.r.y + 56, pop.r.w - 48, TEXT_ROW * (f32)pop.lines.n};
        for (size_t k = 0; k < pop.lines.n; k++) {
            if (k)
                buf_putc(name, ' ');
            buf_puts(name, pop.lines.p[k]);
        }
    } else if (part == ON_FIELD || part == ON_SECRET) {
        *kind = AX_ENTRY;
        *r    = pop.part[part];
        buf_puts(name, str_c(part == ON_SECRET ? "Password"
                             : pop.asks == 4   ? "Name"
                             : pop.heading     ? pop.heading
                                               : ""));
        *focus = pop.focus == part;
    } else if (part == ON_CHECK) {
        *kind = AX_CHECK;
        *r    = pop.part[part];
        *on   = pop.checked;
        buf_puts(name, str_c(more));
    } else {
        *kind = AX_BUTTON;
        *r    = pop.part[part];
        buf_puts(name, str_c(button_text(part)));
    }
    return true;
}

/**
 * Press an object of the open menu or dialog.
 * @param i (int)
 * @return (void)
 */
void ask_ax_do(int i) {
    int ids[8];
    if (i < 0 || i >= ask_ax_count())
        return;
    if (pop.kind == POP_MENU) {
        if (pop.items[i].title && !pop.items[i].disabled)
            finish(pop.items[i].id);
        return;
    }
    dialog_parts(ids);
    if (ids[i] == ON_YES || ids[i] == ON_NO || ids[i] == ON_CHECK)
        press_part(ids[i]);
    else
        ask_ax_focus(i);
}

/**
 * Give the keyboard to an object of the open menu or dialog.
 * @param i (int)
 * @return (void)
 */
void ask_ax_focus(int i) {
    int ids[8], part;
    if (i < 0 || i >= ask_ax_count())
        return;
    if (pop.kind == POP_MENU) {
        if (pop.items[i].title && !pop.items[i].disabled)
            light(i, true);
        return;
    }
    dialog_parts(ids);
    part = ids[i];
    if (part != AX_MSG) {
        pop.focus = part;
        redraw();
        if (pop.w)
            plat_ax_changed(pop.w);
    }
}

/**
 * Return the object of the menu or dialog that has the keyboard.
 * @return (int) -1 for the menu or the dialog itself
 */
int ask_ax_focused(void) {
    int ids[8], n;
    if (pop.kind == POP_MENU)
        return pop.sel;
    if (pop.kind != POP_DIALOG)
        return -1;
    n = dialog_parts(ids);
    for (int i = 0; i < n; i++)
        if (ids[i] == pop.focus)
            return i;
    return -1;
}

/**
 * Write the heading of the open dialog, or nothing for a menu.
 * @param out (Buf*)
 * @return (void)
 */
void ask_ax_title(Buf* out) {
    if (pop.kind == POP_DIALOG && pop.heading)
        buf_puts(out, str_c(pop.heading));
}

/**
 * Write the text of a field of the dialog.
 * @param i (int)
 * @param out (Buf*)
 * @return (bool) false when it is not a field
 */
bool ask_ax_text(int i, Buf* out) {
    int ids[8];
    if (pop.kind != POP_DIALOG || i < 0 || i >= ask_ax_count())
        return false;
    dialog_parts(ids);
    if (ids[i] == ON_FIELD)
        buf_puts(out, buf_str(&pop.field.text));
    else if (ids[i] != ON_SECRET)
        return false;
    return true;
}

/**
 * Write the place of the open menu or dialog.
 * @param out (Rect*)
 * @return (void)
 */
void ask_ax_box(Rect* out) {
    if (pop.kind == POP_MENU)
        layout_menu();
    else if (pop.kind == POP_DIALOG)
        layout_dialog();
    *out = pop.kind == POP_MENU || pop.kind == POP_DIALOG ? pop.r : (Rect){0};
}
