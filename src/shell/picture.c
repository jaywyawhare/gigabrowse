#include "image.h"
#include "kit.h"
#include "os.h"
#include "picture.h"
#include "mirror.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define BAR_H 44.f
#define BTN_H 30.f
#define GAP 6.f
#define BAND_PX (4 << 20)
#define SHARP_PX ((f64)160e6)
#define COPY_PX ((f64)320e6)
#define MOST_PX ((f64)2e9)
#define WAIT_MS 8000.0
#define SAY_MS 300.0
#define LEAST 8.f

typedef enum { PART_VISIBLE, PART_WHOLE, PART_AREA } Part;

typedef struct Shot {
    int tab;
    Page* page;
    char* url;
    bool copy, whole, stop, failed;
    bool ready;
    f32 scale;
    Rect from;
    int w, h, y;
    Surface* full;
    Surface view;
    char *path, *tmp;
    FILE* f;
    PngWriter* png;
    Buf out;
    pthread_t thread;
    bool threaded;
    int rows;
    atomic_bool idle;
    f64 t0;
} Shot;

static struct {
    Win* w;
    int tab;
    u8 part, sel;
    bool drag, ring;
    f32 x0, y0;
    Rect area, page;
    Rect bar, ctl[PC__N];
} ui;

static Shot* job;
static char* last_path;

static const char* const words[PC__N] = {[PC_VISIBLE] = "Visible Part",
                                         [PC_WHOLE]   = "Whole Page",
                                         [PC_AREA]    = "Area",
                                         [PC_COPY]    = "Copy",
                                         [PC_SAVE]    = "Save",
                                         [PC_CLOSE]   = "Cancel"};

/**
 * Compress the rows that were painted last; runs in a thread of its own.
 * @param ud (void*) Shot
 * @return (void*) NULL
 */
static void* compress(void* ud) {
    Shot* s = ud;
    if (!s->png)
        s->png = png_writer_new(s->w, s->h, false, &s->out);
    png_writer_rows(s->png, &s->view, s->rows, &s->out);
    if (s->f) {
        s->failed |= fwrite(s->out.p, 1, s->out.n, s->f) != s->out.n;
        s->out.n = 0;
    }
    atomic_store(&s->idle, true);
    return NULL;
}

/**
 * Hand rows to the thread.
 * @param s (Shot*)
 * @param rows (int)
 * @return (void)
 */
static void hand_over(Shot* s, int rows) {
    s->rows = rows;
    s->y += rows;
    atomic_store(&s->idle, false);
    s->threaded = pthread_create(&s->thread, NULL, compress, s) == 0;
    if (!s->threaded)
        compress(s);
}

/**
 * Forget the picture that is being made, with its unfinished file.
 * @return (void)
 */
static void drop_job(void) {
    Shot* s = job;
    job     = NULL;
    if (!s)
        return;
    if (s->threaded)
        pthread_join(s->thread, NULL);
    if (s->f)
        fclose(s->f);
    if (s->tmp)
        os_remove(s->tmp);
    png_writer_free(s->png);
    if (s->full)
        surface_free(s->full);
    buf_free(&s->out);
    free(s->path);
    free(s->tmp);
    free(s->url);
    free(s);
}

/**
 * End the picture that is being made, if there is one: the browser quits.
 * @return (void)
 */
void picture_end(void) {
    drop_job();
    free(last_path);
    last_path = NULL;
    ui.w      = NULL;
}

/**
 * Show the file of the last picture where it is.
 * @param w (Win*)
 * @return (void)
 */
static void reveal(Win* w) {
    UNUSED(w);
    if (last_path)
        plat_reveal(last_path);
}

/**
 * Give the file of a finished picture its name.
 * @param s (Shot*)
 * @return (bool)
 */
static bool put_in_place(Shot* s) {
    if (os_exists(s->path)) {
        char* path = downloads_new_path(str_c(strrchr(s->path, '/') + 1));
        free(s->path);
        s->path = path;
    }
    return os_rename(s->tmp, s->path);
}

/**
 * Put a finished picture where it belongs, and say so.
 * @param w (Win*)
 * @return (void)
 */
static void deliver(Win* w) {
    Shot* s = job;
    bool ok = !s->failed;
    if (s->copy)
        ok = plat_clip_picture(buf_str(&s->out));
    else {
        ok &= fclose(s->f) == 0;
        s->f = NULL;
        ok   = ok && put_in_place(s);
        if (ok) {
            free(last_path);
            last_path = str_dupz(str_c(s->path));
        }
    }
    if (!ok)
        win_toast(w, s->copy ? "The picture could not be copied" : "The picture could not be saved",
                  0);
    else if (s->copy)
        win_toast(w, "Picture copied", 0);
    else
        win_toast_call(w, "Picture saved to Downloads", "Show", reveal);
    access_say(w, "%s",
               !ok       ? tr("Taking the picture failed")
               : s->copy ? tr("Picture copied")
                         : tr("Picture saved"));
    if (ok && !s->copy)
        free(s->tmp);
    if (ok && !s->copy)
        s->tmp = NULL;
    drop_job();
    win_dirty(w, DIRTY(L_PICTURE));
}

/**
 * Find the window with the tab that a picture is made of, and make its App the one at work.
 * @param t (Tab**) set to the tab
 * @return (Win*) or NULL when the page is gone
 */
static Win* window_of(Tab** t) {
    EACH_APP(a) {
        for (size_t i = 0; i < a->wins.n; i++) {
            Win* w = a->wins.p[i];
            for (size_t k = 0; k < w->tabs.n; k++) {
                *t = w->tabs.p[k];
                if ((*t)->id == job->tab && (*t)->page == job->page) {
                    app_enter(a);
                    return w;
                }
            }
        }
    }
    return NULL;
}

/**
 * Find how large the picture of a whole page is, and how large its bands are.
 * @param s (Shot*)
 * @param dpr (f32) of its window
 * @return (bool)
 */
static bool measure_whole(Shot* s, f32 dpr) {
    if (!page_extent(s->page, &s->from))
        return false;
    s->scale       = dpr * page_zoom(s->page);
    const f64 much = (f64)s->from.w * s->scale * s->from.h * s->scale;
    if (much > SHARP_PX && dpr > 1)
        s->scale /= dpr;
    s->w           = CLAMP((int)ceilf(s->from.w * s->scale), 1, 16384);
    const f64 high = ceil((f64)s->from.h * s->scale);
    if (!(high * s->w <= (s->copy ? COPY_PX : MOST_PX)))
        return false;
    s->h = MAX(1, (int)high);
    if (s->full)
        surface_free(s->full);
    s->full = surface_new(s->w, CLAMP(BAND_PX / s->w, 16, s->h));
    if (s->full)
        s->view = *s->full;
    return s->full != NULL;
}

/**
 * Wait until the pictures of a whole page have come, but not for ever, and measure it again then.
 * @param now (f64)
 * @param dpr (f32)
 * @return (bool) true: not yet, or the picture has failed
 */
static bool still_waits(f64 now, f32 dpr) {
    if (job->ready || !job->whole)
        return false;
    if (page_fetch_images(job->page) && now - job->t0 < WAIT_MS)
        return true;
    job->ready  = true;
    job->failed = !measure_whole(job, dpr);
    return job->failed;
}

/**
 * Go on with the picture that is being made.
 * @param now (f64)
 * @return (f64) when to come again; INFINITY when nothing is to do
 */
f64 picture_pump(f64 now) {
    if (!job)
        return INFINITY;
    if (!atomic_load(&job->idle))
        return now + 8;
    KEEP_APP;
    if (job->threaded)
        pthread_join(job->thread, NULL);
    job->threaded = false;
    Tab* t        = NULL;
    Win* w        = window_of(&t);
    if (w)
        win_dirty(w, DIRTY(L_PICTURE));
    if (!w || job->stop || job->failed || !str_eq(str_c(t->url), str_c(job->url))) {
        if (w && !job->stop)
            win_toast(w, "The picture could not be taken", 0);
        drop_job();
        return now;
    }
    if (job->y >= job->h) {
        deliver(w);
        return now;
    }
    if (still_waits(now, w->dpr)) {
        if (!job->failed)
            return now + 50;
        win_toast(w, "The picture could not be taken", 0);
        drop_job();
        return now;
    }
    const int rows  = MIN(job->full->h, job->h - job->y);
    const Rect part = {job->from.x, job->from.y + (f32)job->y / job->scale,
                       (f32)job->w / job->scale, (f32)job->full->h / job->scale};
    PG(page_paint_part(job->page, part, job->scale, job->full));
    if (!job)
        return now;
    hand_over(job, rows);
    return now + 8;
}

/**
 * Open the file that a picture goes to, under a name of its own until it is complete.
 * @param s (Shot*)
 * @param t (const Tab*)
 * @return (bool)
 */
static bool open_file(Shot* s, const Tab* t) {
    Buf b    = {0};
    Str name = str_trim(str_cut(str_c(t->title && *t->title ? t->title : t->url), 80));
    for (size_t i = 0; i < name.n; i++)
        buf_putc(&b, (u8)name.p[i] < ' ' || strchr("/\\:*?\"<>|", name.p[i]) ? ' ' : name.p[i]);
    while (b.n && (b.p[0] == '.' || b.p[0] == ' '))
        memmove(b.p, b.p + 1, --b.n);
    if (!b.n)
        buf_puts(&b, tr_text(S("Page")));
    buf_puts(&b, S(".png"));
    os_safe_name(&b);
    s->path = downloads_new_path(buf_str(&b));
    s->tmp  = downloads_part(s->path);
    buf_free(&b);
    s->f = fopen(s->tmp, "wbx");
    return s->f != NULL;
}

/**
 * Paint what is on screen, and choose the part of it that is wanted.
 * @param s (Shot*)
 * @param w (Win*)
 * @param area (Rect) window points
 * @return (bool)
 */
static bool measure_seen(Shot* s, Win* w, Rect area) {
    const f32 k  = w->dpr;
    const int pw = (int)lroundf(w->g.page.w * k), ph = (int)lroundf(w->g.page.h * k);
    s->full = surface_new(MAX(1, pw), MAX(1, ph));
    if (!s->full)
        return false;
    PG(page_paint(s->page, s->full));
    area         = mirror_rect_in(w->g.page, area);
    const int x0 = CLAMP((int)lroundf((area.x - w->g.page.x) * k), 0, pw - 1),
              y0 = CLAMP((int)lroundf((area.y - w->g.page.y) * k), 0, ph - 1),
              x1 = CLAMP((int)lroundf((area.x + area.w - w->g.page.x) * k), x0 + 1, pw),
              y1 = CLAMP((int)lroundf((area.y + area.h - w->g.page.y) * k), y0 + 1, ph);
    s->view      = *s->full;
    s->view.w = s->w = x1 - x0;
    s->view.h = s->h = y1 - y0;
    s->view.px += (size_t)y0 * (size_t)s->full->stride + (size_t)x0;
    return true;
}

/**
 * Begin a picture of the page that a window shows.
 * @param w (Win*)
 * @param part (Part)
 * @param area (Rect) window points, for PART_AREA
 * @param copy (bool) to the clipboard instead of a file
 * @return (bool) false when it could not begin, which the window says
 */
static bool begin(Win* w, Part part, Rect area, bool copy) {
    Tab* t = win_tab(w);
    if (job || app.in_page)
        return false;
    Shot* s  = xcalloc(1, sizeof *s);
    s->tab   = t->id;
    s->page  = t->page;
    s->url   = str_dupz(str_c(t->url));
    s->copy  = copy;
    s->whole = part == PART_WHOLE;
    s->t0    = now_ms();
    atomic_init(&s->idle, true);
    job           = s;
    const bool ok = part == PART_WHOLE ? measure_whole(s, w->dpr)
                                       : measure_seen(s, w, part == PART_AREA ? area : w->g.page);
    if (!ok || (!copy && !open_file(s, t))) {
        win_toast(w,
                  copy && s->whole  ? "This page is too long for the clipboard. Save it instead"
                  : !ok && s->whole ? "This page is too long for a picture"
                                    : "The picture could not be taken",
                  0);
        drop_job();
        return false;
    }
    if (!s->whole)
        hand_over(s, s->h);
    plat_wake();
    return true;
}

/**
 * Tell whether a tab shows something that a picture can be taken of.
 * @param t (const Tab*) or NULL
 * @return (bool)
 */
bool picture_can(const Tab* t) { return t && t->page && !t->pending && !job; }

/**
 * Tell whether the pointer over the page chooses an area.
 * @param w (const Win*)
 * @return (bool)
 */
bool picture_covers(const Win* w) { return ui.w == w; }

/**
 * Take the bar away.
 * @param w (Win*)
 * @return (void)
 */
static void close_bar(Win* w) {
    ui.w = NULL;
    win_dirty(w, DIRTY_UI);
    plat_cursor(w, w->hover.kind == H_PAGE ? win_tab(w)->cursor : CUR_DEFAULT);
    plat_ax_changed(w);
}

/**
 * Forget the bar of a window that closes.
 * @param w (const Win*)
 * @return (void)
 */
void picture_gone(const Win* w) {
    if (ui.w == w)
        ui.w = NULL;
}

/**
 * Show the bar to choose what the picture is of.
 * @param w (Win*)
 * @return (void)
 */
void picture_open(Win* w) {
    Tab* t = win_tab(w);
    if (ui.w == w) {
        close_bar(w);
        return;
    }
    if (!picture_can(t))
        return;
    if (ui.w)
        close_bar(ui.w);
    win_close_popups(w);
    win_focus(w, FOCUS_PAGE);
    if (win_tab(w) != t || app.in_page)
        return;
    ui.w    = w;
    ui.tab  = t->id;
    ui.part = PART_VISIBLE;
    ui.sel  = PC_SAVE;
    ui.drag = false;
    ui.ring = app.voiceover;
    ui.area = (Rect){0};
    PG(page_mouse_leave(t->page));
    win_dirty(w, DIRTY_UI);
    plat_cursor(w, w->hover.kind == H_PAGE ? CUR_CROSSHAIR : CUR_DEFAULT);
    access_say(
        w, tr("Take a picture. Tab goes through what it can be of, Return saves it, Escape ends "
              "this"));
    plat_ax_changed(w);
}

/**
 * Close the bar when its page is not shown any more; called before every frame.
 * @param w (Win*)
 * @return (void)
 */
void picture_frame(Win* w) {
    if (ui.w == w && (!win_tab(w) || win_tab(w)->id != ui.tab || w->focus != FOCUS_PAGE))
        close_bar(w);
}

/**
 * Choose an area in the middle of the page when there is none, for the keyboard.
 * @param w (Win*)
 * @return (void)
 */
static void start_area(Win* w) {
    const Rect p = w->g.page;
    ui.part      = PART_AREA;
    if (rect_empty(ui.area))
        ui.area =
            (Rect){roundf(p.x + p.w / 4), roundf(p.y + p.h / 4), roundf(p.w / 2), roundf(p.h / 2)};
}

/**
 * Do what a control of the bar says.
 * @param w (Win*)
 * @param i (int) a PictureControl
 * @return (void)
 */
void picture_press(Win* w, int i) {
    if (job && i == PC_CLOSE)
        job->stop = true;
    if (ui.w != w)
        return;
    if (i > PC_BAR && i < PC__N)
        ui.sel = (u8)i;
    win_dirty(w, DIRTY(L_PICTURE));
    if (i == PC_VISIBLE || i == PC_WHOLE)
        ui.part = i == PC_WHOLE ? PART_WHOLE : PART_VISIBLE;
    else if (i == PC_AREA)
        start_area(w);
    else if (i == PC_CLOSE)
        close_bar(w);
    else if (i == PC_COPY || i == PC_SAVE) {
        close_bar(w);
        begin(w, (Part)ui.part, ui.area, i == PC_COPY);
    }
}

/**
 * Move or resize the area with an arrow key.
 * @param w (Win*)
 * @param dx (f32)
 * @param dy (f32)
 * @param size (bool) resize it
 * @return (void)
 */
static void nudge(Win* w, f32 dx, f32 dy, bool size) {
    const Rect p = w->g.page;
    Rect* a      = &ui.area;
    if (mirrored()) {
        a->x = size ? a->x : a->x - dx;
        a->x -= size ? dx : 0;
        a->w += size ? dx : 0;
        dx = 0;
    }
    if (size) {
        a->w = CLAMP(a->w + dx, LEAST, p.x + p.w - a->x);
        a->h = CLAMP(a->h + dy, LEAST, p.y + p.h - a->y);
    } else {
        a->x = CLAMP(a->x + dx, p.x, p.x + p.w - a->w);
        a->y = CLAMP(a->y + dy, p.y, p.y + p.h - a->h);
    }
}

/**
 * Handle a key while the bar is shown.
 * @param w (Win*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) true when the page is not to get it
 */
bool picture_key(Win* w, const KeyInfo* k, bool dn) {
    if (ui.w != w)
        return false;
    if (!dn || k->meta || k->ctrl || k->alt)
        return true;
    const int dx   = str_eq(k->key, S("ArrowRight")) - str_eq(k->key, S("ArrowLeft")),
              dy   = str_eq(k->key, S("ArrowDown")) - str_eq(k->key, S("ArrowUp"));
    const bool tab = str_eq(k->key, S("Tab"));
    if (str_eq(k->key, S("Escape")))
        close_bar(w);
    else if (str_eq(k->key, S("Enter")) || str_eq(k->key, S(" ")))
        picture_press(w, ui.sel);
    else if ((dx || dy) && ui.sel == PC_AREA && ui.part == PART_AREA)
        nudge(w, 10 * (f32)dx, 10 * (f32)dy, k->shift);
    else if (dx || tab) {
        const int by = tab ? (k->shift ? -1 : 1) : dx, n = PC__N - PC_VISIBLE;
        ui.sel  = (u8)(PC_VISIBLE + (ui.sel - PC_VISIBLE + by + n) % n);
        ui.ring = true;
        plat_ax_changed(w);
    }
    win_dirty(w, DIRTY(L_PICTURE));
    return true;
}

/**
 * Keep typed text and editing commands from the page while the bar is shown; Copy copies.
 * @param w (Win*)
 * @param cmd (Str) of AppKit, empty for text
 * @return (bool) true when the page is not to get it
 */
bool picture_edit(Win* w, Str cmd) {
    if (ui.w != w)
        return false;
    if (str_eq(cmd, S("copy")))
        picture_press(w, PC_COPY);
    return true;
}

/**
 * Handle a press on the page while the bar is shown: an area begins.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @param button (int) another than the first ends this
 * @return (bool) true when the page is not to get it
 */
bool picture_down(Win* w, f32 x, f32 y, int button) {
    if (ui.w != w)
        return false;
    if (button) {
        close_bar(w);
        return true;
    }
    ui.drag = true;
    ui.x0   = x;
    ui.y0   = y;
    return true;
}

/**
 * Go on with an area while the pointer is dragged.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool) false when none is being chosen
 */
bool picture_drag(Win* w, f32 x, f32 y) {
    if (ui.w != w || !ui.drag)
        return false;
    const Rect p = w->g.page;
    x            = CLAMP(x, p.x, p.x + p.w);
    y            = CLAMP(y, p.y, p.y + p.h);
    if (fabsf(x - ui.x0) >= LEAST && fabsf(y - ui.y0) >= LEAST) {
        ui.part = PART_AREA;
        ui.area = (Rect){MIN(x, ui.x0), MIN(y, ui.y0), fabsf(x - ui.x0), fabsf(y - ui.y0)};
    }
    win_dirty(w, DIRTY(L_PICTURE));
    return true;
}

/**
 * End an area where the button of the mouse came up.
 * @param w (Win*)
 * @return (bool) false when none was being chosen
 */
bool picture_up(Win* w) {
    const bool was = ui.w == w && ui.drag;
    ui.drag        = false;
    return was;
}

/**
 * Tell whether a picture of this window is taking so long that the bar shows how far it is.
 * @param w (const Win*)
 * @return (bool)
 */
static bool busy(const Win* w) {
    if (!job || !job->whole || now_ms() - job->t0 < SAY_MS)
        return false;
    for (size_t i = 0; i < w->tabs.n; i++)
        if (w->tabs.p[i]->id == job->tab)
            return true;
    return false;
}

/**
 * Lay the bar out at the lower edge of the page; over what is beside it when that is narrow.
 * @param w (Win*)
 * @return (void)
 */
void picture_layout(Win* w) {
    const bool wait = busy(w);
    if (!wait && ui.w != w)
        return;
    const Rect p = w->g.page;
    if (!wait && !rect_empty(ui.area) && (p.w != ui.page.w || p.h != ui.page.h)) {
        ui.area = (Rect){0};
        ui.part = ui.part == PART_AREA ? PART_VISIBLE : ui.part;
    }
    ui.page  = p;
    f32 wide = 14, size[PC__N] = {0};
    for (int i = PC_VISIBLE; i < PC__N; i++) {
        ui.ctl[i] = (Rect){0};
        if (wait && i != PC_CLOSE)
            continue;
        size[i] = ceilf(ui_text_w(tr_text(str_c(words[i])), T_TAB_ON)) + 24;
        wide += size[i] + (i == PC_COPY || i == PC_VISIBLE ? 0 : GAP) + (i == PC_COPY ? 18 : 0);
    }
    if (wait)
        wide += 210;
    if (wide > w->w - 16) {
        const f32 k = MAX(.5f, (w->w - 16) / wide);
        for (int i = 0; i < PC__N; i++)
            size[i] *= k;
        wide *= k;
    }
    const f32 left = MIN(p.x + (p.w - wide) / 2, w->w - 8 - wide);

    ui.bar = (Rect){roundf(MAX(left, 8)), p.y + p.h - BAR_H - 20, wide, BAR_H};
    f32 x  = ui.bar.x + ui.bar.w - 7;
    for (int i = PC__N - 1; i >= PC_VISIBLE; i--) {
        if (!(size[i] > 0))
            continue;
        ui.ctl[i] = (Rect){x - size[i], ui.bar.y + (BAR_H - BTN_H) / 2, size[i], BTN_H};
        x -= size[i] + (i == PC_COPY ? 18 : GAP);
    }
}

/**
 * Return where a control is.
 * @param w (const Win*)
 * @param i (int) a PictureControl
 * @return (Rect) empty when it is not shown
 */
Rect picture_rect(const Win* w, int i) {
    if ((ui.w != w && !busy(w)) || i < 0 || i >= PC__N)
        return (Rect){0};
    return i == PC_BAR ? ui.bar : ui.ctl[i];
}

/**
 * Return what of the bar is at a point.
 * @param w (const Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE when there is nothing
 */
HitId picture_hit(const Win* w, f32 x, f32 y) {
    if (!in(picture_rect(w, PC_BAR), x, y))
        return (HitId){H_NONE, 0};
    for (int i = PC_VISIBLE; i < PC__N; i++)
        if (in(ui.ctl[i], x, y))
            return (HitId){H_PICTURE, i};
    return (HitId){H_PICTURE, PC_BAR};
}

/**
 * Return all that is drawn: the bar, and while an area can be chosen what covers the page.
 * @param w (const Win*)
 * @return (Rect)
 */
Rect picture_drawn(const Win* w) {
    const Rect bar = grow(ui.bar, 28);
    return ui.w == w ? rect_union(w->g.page, bar) : busy(w) ? bar : (Rect){0};
}

/**
 * Tell whether a choice of the bar holds.
 * @param i (int) a PictureControl
 * @return (bool)
 */
bool picture_chosen(int i) { return i >= PC_VISIBLE && i <= PC_AREA && ui.part == i - PC_VISIBLE; }

/**
 * Append what assistive technology calls a control.
 * @param i (int)
 * @param out (Buf*)
 * @return (void)
 */
void picture_name(int i, Buf* out) {
    buf_puts(out, i > PC_BAR && i < PC__N ? str_c(words[i]) : tr_text(S("Picture of the page")));
}

/**
 * Darken the page around the area that is chosen, and say how large it is.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
static void paint_area(Win* w, Canvas* c, const Theme* t) {
    const Rect p = w->g.page, a = ui.area;
    if (ui.part != PART_AREA || rect_empty(a)) {
        ui_border(c, p, chrome_radius(w, L_PAGE), 3, t->accent);
        return;
    }
    const Paint dark   = paint_color((Color){0, 0, 0, .45f});
    const Rect round[] = {{p.x, p.y, p.w, a.y - p.y},
                          {p.x, a.y, a.x - p.x, a.h},
                          {a.x + a.w, a.y, p.x + p.w - a.x - a.w, a.h},
                          {p.x, a.y + a.h, p.w, p.y + p.h - a.y - a.h}};
    canvas_save(c);
    Path in_page = {0};
    const f32 r  = chrome_radius(w, L_PAGE);
    path_rrect(&in_page, p, (f32[8]){r, r, r, r, r, r, r, r});
    canvas_clip_path(c, &in_page, false);
    for (size_t i = 0; i < ARRAY_LEN(round); i++)
        if (!rect_empty(round[i]))
            canvas_fill_rect(c, round[i], &dark);
    ui_border(c, grow(a, 1.5f), 0, 1.5f, (Color){1, 1, 1, .95f});
    char size[40];
    snprintf(size, sizeof size, "%d × %d", (int)lroundf(a.w * w->dpr), (int)lroundf(a.h * w->dpr));
    const f32 wide = ceilf(ui_text_w(str_c(size), T_SMALL)) + 16;
    const Rect tag = {a.x, a.y >= p.y + 30 ? a.y - 28 : a.y + 6, wide, 22};
    ui_rrect(c, tag, 6, (Color){0, 0, 0, .75f});
    ui_text(c, tag, str_c(size), T_SMALL, (Color){1, 1, 1, 1}, TX_CENTER);
    canvas_restore(c);
    path_free(&in_page);
}

/**
 * Draw a button of the bar.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param i (int) a PictureControl
 * @return (void)
 */
static void paint_ctl(Win* w, Canvas* c, const Theme* t, int i) {
    const Rect r    = ui.ctl[i];
    const bool main = i == PC_SAVE, on = ui.w == w && picture_chosen(i);
    if (rect_empty(r))
        return;
    if (main)
        ui_rrect(c, r, 7, t->fill);
    else if (on)
        ui_rrect(c, r, 7, t->press);
    else if (i >= PC_COPY)
        paint_quiet(c, t, r, 1 / w->dpr);
    paint_hot(w, c, t, r, 7, H_PICTURE, i);
    if (ui.ring && ui.w == w && ui.sel == i)
        ui_border(c, grow(r, 2.5f), 9, 2, t->accent);
    ui_text(c, r, str_c(words[i]), on || i >= PC_COPY ? T_TAB_ON : T_TAB,
            main ? t->on_accent : t->text, TX_CENTER);
}

/**
 * Draw the bar, and what of the page is not in the picture.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @return (void)
 */
void picture_paint(Win* w, Canvas* c, const Theme* t) {
    const bool wait = ui.w != w;
    if (wait && !busy(w))
        return;
    if (!wait)
        paint_area(w, c, t);
    paint_card(c, t, ui.bar, 12, 1 / w->dpr);
    if (wait) {
        char say[120];
        snprintf(say, sizeof say, tr("Taking the picture… %d%%"),
                 (int)(100 * (f64)(job->y - (atomic_load(&job->idle) ? 0 : job->rows)) / job->h));
        ui_text(c, (Rect){ui.bar.x + 16, ui.bar.y, ui.ctl[PC_CLOSE].x - ui.bar.x - 24, BAR_H},
                str_c(say), T_BODY, t->text, TX_FADE);
    } else {
        const Paint line = paint_color(t->card_edge);
        canvas_fill_rect(
            c, (Rect){snap(ui.ctl[PC_COPY].x - 9, w->dpr), ui.bar.y + 11, 1 / w->dpr, BAR_H - 22},
            &line);
    }
    for (int i = PC_VISIBLE; i < PC__N; i++)
        paint_ctl(w, c, t, i);
}

/**
 * Tell whether the address of a tab is one that others can open.
 * @param t (const Tab*) or NULL
 * @return (bool)
 */
bool share_can(const Tab* t) { return t && is_web_url(str_c(t->url)); }

/**
 * Open the menu of the system to hand the address of a page to a program or a person.
 * @param w (Win*)
 * @return (void)
 */
void share_page(Win* w) {
    const Tab* t = win_tab(w);
    if (!share_can(t) || app.in_page)
        return;
    const Rect r = rect_empty(w->g.star) ? chrome_rect(w, (HitId){H_ADDR, 0}) : w->g.star;
    plat_share(w, r, str_c(t->url), str_c(t->title && *t->title ? t->title : t->url));
}
