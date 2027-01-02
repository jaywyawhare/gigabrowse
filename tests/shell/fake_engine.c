#include "../scratch.h"
#include "engine.h"
#include "aria.h"
#include "authn.h"
#include "fake_engine.h"
#include "fake_ext.h"
#include "media.h"
#include <stddef.h>
#include <math.h>

struct Browser {
    bool dark;
    Net* net;
};

struct Page {
    Browser* b;
    PageHost h;
    VEC(char*) hist;
    int at;
    Buf html;
    int w, hgt;
    f32 dpr, zoom;
    bool dark, paint, hidden, focused;
    PageLook look;
    f64 due;
    Document* doc;
    const char* dragged;
    bool fullscreen, locked;
    u32 doc_id;
    AvInfo av;
    Element player;
    PageVideo film;
};

struct PageState {
    VEC(char*) hist;
    int at;
};

FakeLog fake;
const CanvasSum* fake_sum;
Rect fake_end;

/**
 * Append a word to the log of calls.
 * @param s (const char*)
 * @return (void)
 */
static void log_(const char* s) {
    if (fake.n)
        buf_putc(&fake.b, ' ');
    buf_puts(&fake.b, str_c(s));
}

bool fake_with_net;
Page* fake_last_page;

/**
 * Create a browser; it has a network only when fake_with_net is set.
 * @param c (const BrowserConfig*)
 * @return (Browser*)
 */
Browser* browser_new(const BrowserConfig* c) {
    Browser* b = xcalloc(1, sizeof *b);
    b->dark    = c->dark;
    if (fake_with_net)
        b->net = net_new(&(NetConfig){.user_agent = "fake", .profile_dir = c->profile_dir});
    return b;
}

/**
 * Free a browser.
 * @param b (Browser*)
 * @return (void)
 */
void browser_free(Browser* b) {
    if (b->net)
        net_free(b->net);
    free(b);
}

/**
 * Return the network, or NULL.
 * @param b (Browser*)
 * @return (Net*)
 */
Net* browser_net(Browser* b) { return b->net; }

/**
 * Create a page without history and remember it in fake_last_page.
 * @param b (Browser*)
 * @param h (const PageHost*)
 * @param w (int)
 * @param hgt (int)
 * @param dpr (f32)
 * @return (Page*)
 */
Page* page_new(Browser* b, const PageHost* h, int w, int hgt, f32 dpr) {
    Page* p               = xcalloc(1, sizeof *p);
    p->b                  = b;
    p->h                  = *h;
    p->w                  = w;
    p->hgt                = hgt;
    p->dpr                = dpr;
    p->zoom               = 1;
    p->at                 = -1;
    p->due                = INFINITY;
    return fake_last_page = p;
}

/**
 * Free a page.
 * @param p (Page*)
 * @return (void)
 */
void page_free(Page* p) {
    for (size_t i = 0; i < p->hist.n; i++)
        free(p->hist.p[i]);
    vec_free(&p->hist);
    buf_free(&p->html);
    if (p->doc)
        doc_free(p->doc);
    free(p);
}

/**
 * Show the current history entry: build internal pages and report URL, title and progress.
 * @param p (Page*)
 * @return (void)
 */
static void show(Page* p) {
    Str u      = str_c(p->hist.p[p->at]);
    p->html.n  = 0;
    bool fails = str_starts(u, S("https://fail.")), own = false;
    Document* d = doc_new(true);
    if ((fails || !str_starts(u, S("http"))) && p->h.build_page) {
        own = p->h.build_page(p->h.ud, p, d, u, fails ? S("could not resolve host") : S(""));
        html_serialize(&d->n, false, &p->html);
    }
    if (p->doc)
        doc_free(p->doc);
    static u32 ids;
    p->doc    = d;
    p->doc_id = ++ids;
    if (p->h.url)
        p->h.url(p->h.ud, u);
    if (p->h.security)
        p->h.security(p->h.ud, str_starts(u, S("https:")) ? 1 : 0);
    if (p->h.loading)
        p->h.loading(p->h.ud, true, .4f);
    Str t = u;
    if (own || p->html.n) {
        ptrdiff_t a = str_find(buf_str(&p->html), S("<title>")),
                  e = str_find(buf_str(&p->html), S("</title>"));
        if (a >= 0 && e > a)
            t = str_sub(buf_str(&p->html), (size_t)a + 7, (size_t)e);
    }
    if (p->h.title)
        p->h.title(p->h.ud, t);
    p->due   = now_ms() + 30;
    p->paint = true;
    if (p->h.invalidate)
        p->h.invalidate(p->h.ud);
}

/**
 * Whose link the host opens does not matter here.
 * @param b (Browser*)
 * @param from (Page*)
 * @return (void)
 */
void page_lead(Browser* b, Page* from) {
    UNUSED(b);
    UNUSED(from);
}

/**
 * Go to a URL, dropping the entries after the current one.
 * @param p (Page*)
 * @param u (Str)
 * @return (void)
 */
void page_navigate(Page* p, Str u) {
    while ((int)p->hist.n > p->at + 1)
        free(vec_pop(&p->hist));
    vec_push(&p->hist, str_dupz(u));
    p->at++;
    show(p);
}

/**
 * Go to a URL and use html as its markup.
 * @param p (Page*)
 * @param html (Str)
 * @param u (Str)
 * @return (void)
 */
void page_load_html(Page* p, Str html, Str u) {
    page_navigate(p, u);
    p->html.n = 0;
    buf_puts(&p->html, html);
}

/**
 * Log a reload and show the entry again.
 * @param p (Page*)
 * @param b (bool)
 * @return (void)
 */
void page_reload(Page* p, bool b) {
    log_("reload");
    show(p);
}

/**
 * End loading without a report.
 * @param p (Page*)
 * @return (void)
 */
void page_stop(Page* p) { p->due = INFINITY; }

/**
 * Tell whether there is a history entry d steps away.
 * @param p (Page*)
 * @param d (int)
 * @return (bool)
 */
bool page_can_go(Page* p, int d) { return p->at + d >= 0 && p->at + d < (int)p->hist.n; }

/**
 * Move by d history entries; false when there is none.
 * @param p (Page*)
 * @param d (int)
 * @return (bool)
 */
bool page_go(Page* p, int d) {
    if (!page_can_go(p, d))
        return false;
    p->at += d;
    show(p);
    return true;
}

/**
 * Handle network events and end loading 30 ms after it began; true when it ended.
 * @param p (Page*)
 * @param ms (f64)
 * @return (bool)
 */
bool page_step(Page* p, f64 ms) {
    if (p->b->net)
        net_poll(p->b->net);
    if (now_ms() >= p->due) {
        p->due = INFINITY;
        p->h.loading(p->h.ud, false, 1);
        return true;
    }
    return false;
}

/**
 * Return when page_step() has something to do, INFINITY for never.
 * @param p (Page*)
 * @return (f64)
 */
f64 page_next_wake(Page* p) {
    return p->b->net && net_active(p->b->net) ? MIN(p->due, now_ms() + 5) : p->due;
}

/**
 * Step for at most ms milliseconds, or until loading has ended.
 * @param p (Page*)
 * @param ms (f64)
 * @return (bool)
 */
bool page_run(Page* p, f64 ms) {
    f64 e = now_ms() + ms;
    while (now_ms() < e && isfinite(p->due)) {
        if (p->h.loading)
            page_step(p, 1);
        else
            p->due = INFINITY;
    }
    return true;
}

/**
 * Store the size and ask for a repaint.
 * @param p (Page*)
 * @param w (int)
 * @param h (int)
 * @param dpr (f32)
 * @return (void)
 */
void page_resize(Page* p, int w, int h, f32 dpr) {
    p->w     = w;
    p->hgt   = h;
    p->dpr   = dpr;
    p->paint = true;
}

/**
 * Store the zoom and ask for a repaint.
 * @param p (Page*)
 * @param z (f32)
 * @return (void)
 */
void page_set_zoom(Page* p, f32 z) {
    p->zoom  = z;
    p->paint = true;
}

/**
 * Return the zoom.
 * @param p (Page*)
 * @return (f32)
 */
f32 page_zoom(Page* p) { return p->zoom; }

/**
 * Store the color scheme and ask for a repaint.
 * @param p (Page*)
 * @param d (bool)
 * @return (void)
 */
void page_set_dark(Page* p, bool d) {
    p->dark  = d;
    p->paint = true;
}

/**
 * Store the look and ask for a repaint.
 * @param p (Page*)
 * @param look (PageLook)
 * @return (void)
 */
void page_set_look(Page* p, PageLook look) {
    p->look  = look;
    p->paint = true;
}

/**
 * Return the look that was set.
 * @param p (Page*)
 * @return (PageLook)
 */
PageLook fake_look(Page* p) { return p->look; }

/**
 * Tell that no page is dark.
 * @param p (Page*)
 * @return (bool)
 */
bool page_is_dark(Page* p) { return false; }

/**
 * Ask for a repaint.
 * @param p (Page*)
 * @return (void)
 */
void page_user_style_changed(Page* p) { p->paint = true; }

/**
 * Do nothing: there is no layout.
 * @param p (Page*)
 * @return (void)
 */
void page_update_rendering(Page* p) {}

/**
 * Tell whether the page wants to be painted.
 * @param p (Page*)
 * @return (bool)
 */
bool page_needs_paint(Page* p) { return p->paint; }

/**
 * Paint bars that look like a heading and lines of text.
 * @param p (Page*)
 * @param t (Surface*)
 * @return (void)
 */
void page_paint(Page* p, Surface* t) {
    p->paint  = false;
    Canvas* c = canvas_new(t);
    canvas_clear(c, p->dark ? (Color){.11f, .11f, .12f, 1} : (Color){1, 1, 1, 1});
    f32 k = p->dpr * p->zoom;
    canvas_set_transform(c, (Mat){k, 0, 0, k, 0, 0});
    Paint q = paint_color((Color){.5f, .5f, .55f, .35f});
    canvas_fill_rect(c, (Rect){60, 50, 340, 26}, &q);
    for (int i = 0; i < 12; i++)
        canvas_fill_rect(c, (Rect){60, 100 + 26 * (f32)i, i % 4 == 3 ? 260 : 560, 11}, &q);
    canvas_free(c);
}

/**
 * Never know what a surface would show.
 * @param p (Page*)
 * @param w (int)
 * @param h (int)
 * @return (const CanvasSum*)
 */
const CanvasSum* page_sum(Page* p, int w, int h) { return fake_sum; }

/**
 * Stand in for the engine: there is nothing to load.
 * @param p (Page*)
 * @return (bool)
 */
bool page_fetch_images(Page* p) { return false; }

/**
 * Stand in for the engine: a document is as large as the page.
 * @param p (Page*)
 * @param out (Rect*)
 * @return (bool)
 */
bool page_extent(Page* p, Rect* out) {
    *out = (Rect){0, 0, 100, 100};
    return p != NULL;
}

/**
 * Stand in for the engine: paint all of the page.
 * @param p (Page*)
 * @param part (Rect)
 * @param scale (f32)
 * @param t (Surface*)
 * @return (void)
 */
void page_paint_part(Page* p, Rect part, f32 scale, Surface* t) { page_paint(p, t); }

/**
 * Paint all of the page.
 * @param p (Page*)
 * @param t (Surface*)
 * @param shown (CanvasSum*)
 * @return (void)
 */
void page_paint_over(Page* p, Surface* t, CanvasSum* shown) {
    page_paint(p, t);
    if (fake_sum)
        *shown = *fake_sum;
}

/**
 * Say that no list is open.
 * @param p (Page*)
 * @return (bool)
 */
bool page_drop_popup(Page* p) { return false; }

/**
 * Let a finger scroll everywhere.
 * @param p (Page*)
 * @param x (f32)
 * @param y (f32)
 * @return (int)
 */
int page_pans(Page* p, f32 x, f32 y) { return 3; }

/**
 * Do nothing: pages in these tests do not listen for fingers.
 * @param p (Page*)
 * @param t (const TouchInfo*)
 * @return (bool)
 */
bool page_touch(Page* p, const TouchInfo* t) { return false; }

/**
 * Do nothing: there is no selection to drag.
 * @param p (Page*)
 * @param grip (int)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
bool page_select_to(Page* p, int grip, f32 x, f32 y) { return false; }

/**
 * Stand in for the engine: the pages are here.
 * @param p (Page*)
 * @return (int) -1
 */
int page_cursor_now(Page* p) { return -1; }

/**
 * Record the position and ask for a pointer cursor.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @return (void)
 */
void page_mouse_move(Page* p, const MouseInfo* m) {
    fake.mx = m->x;
    fake.my = m->y;
    p->h.cursor(p->h.ud, CUR_POINTER);
}

/**
 * Log a button and record its position; a right button asks for a context menu.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @param down (bool)
 * @return (void)
 */
void page_mouse_button(Page* p, const MouseInfo* m, bool down) {
    log_(down ? "down" : "up");
    fake.mx      = m->x;
    fake.my      = m->y;
    fake.buttons = m->buttons;
    if (down && m->button == 2 && p->h.context_menu)
        p->h.context_menu(
            p->h.ud, &(ContextInfo){.x = m->x, .y = m->y, .link = S("https://linked.example/")});
}

/**
 * Log that the pointer left.
 * @param p (Page*)
 * @return (void)
 */
void page_mouse_leave(Page* p) {
    log_("leave");
    if (fake.closer == p)
        p->h.close(p->h.ud);
}

/**
 * Add up the wheel movement.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @return (bool)
 */
bool page_wheel(Page* p, const MouseInfo* m) {
    fake.wheel += m->wheel_y;
    return true;
}

/**
 * Log a key that went down, and count one that went up.
 * @param p (Page*)
 * @param k (const KeyInfo*)
 * @param down (bool)
 * @return (void)
 */
void page_key(Page* p, const KeyInfo* k, bool down) {
    if (!down) {
        fake.ups++;
        if (fake.closes)
            p->h.close(p->h.ud);
        return;
    }
    buf_printf(&fake.b, "%skey:" STR_FMT "/" STR_FMT "/%d", fake.n ? " " : "", STR_ARG(k->key),
               STR_ARG(k->code), k->keycode);
}

/**
 * Tell whether text is selected in a page.
 * @param p (Page*)
 * @return (bool)
 */
bool page_text_chosen(Page* p) { return fake.chosen; }

/**
 * Tell whether the page keeps keys for itself.
 * @param p (Page*)
 * @return (bool)
 */
bool page_key_taken(Page* p) { return fake.keeps; }

/**
 * Log text input, as mark while it is being composed.
 * @param p (Page*)
 * @param s (Str)
 * @param comp (bool)
 * @return (void)
 */
void page_insert_text(Page* p, Str s, bool comp) {
    buf_printf(&fake.b, "%s%s:" STR_FMT, fake.n ? " " : "", comp ? "mark" : "text", STR_ARG(s));
}

/**
 * Log an editing command.
 * @param p (Page*)
 * @param c (const char*)
 * @return (bool) false for Escape
 */
bool page_edit_command(Page* p, const char* c) {
    buf_printf(&fake.b, "%scmd:%s", fake.n ? " " : "", c);
    return strcmp(c, "cancelOperation") != 0;
}

/**
 * Log that the Tab key wants to leave, and let it as told.
 * @param p (Page*)
 * @param forward (bool)
 * @return (bool)
 */
bool page_tab_out(Page* p, bool forward) {
    log_(forward ? "out+" : "out-");
    return fake.tab_out;
}

/**
 * Log that the Tab key comes in.
 * @param p (Page*)
 * @param forward (bool)
 * @return (void)
 */
void page_tab_in(Page* p, bool forward) { log_(forward ? "in+" : "in-"); }

/**
 * Do nothing: what is beneath a page is up to the test.
 * @param b (Browser*)
 * @param on (bool)
 * @return (void)
 */
void browser_videos_beneath(Browser* b, bool on) {}

/**
 * Do nothing: nothing moves here.
 * @param b (Browser*)
 * @param h (const PartHost*)
 * @return (void)
 */
void browser_parts(Browser* b, const PartHost* h) {}

/**
 * Give no moving parts.
 * @param p (Page*)
 * @param n (int*)
 * @return (const PagePart*)
 */
const PagePart* page_parts(Page* p, int* n) {
    *n = 0;
    return NULL;
}

/**
 * Take no notice: these pages have no process of their own.
 * @param p (Page*)
 * @return (void)
 */
void page_painted(Page* p) {}

/**
 * Say every picture by its message.
 * @param p (Page*)
 * @return (bool)
 */
bool page_streams(Page* p) { return false; }

/**
 * Never move a page.
 * @param p (Page*)
 * @param target (Surface*)
 * @param shown (CanvasSum*)
 * @param front (const Surface*)
 * @param there (const CanvasSum*)
 * @return (bool)
 */
bool page_paint_moved(Page* p, Surface* target, CanvasSum* shown, const Surface* front,
                      const CanvasSum* there) {
    return false;
}

/**
 * Do nothing: these pages have no frames of their own.
 * @param p (Page*)
 * @param at (f64)
 * @param every (f64)
 * @return (void)
 */
void page_set_beat(Page* p, f64 at, f64 every) {}

/**
 * Give the video beneath a page, if the test has put one there.
 * @param p (Page*)
 * @param n (int*)
 * @return (const PageVideo*)
 */
const PageVideo* page_videos(Page* p, int* n) {
    *n = p->film.f != NULL;
    return &p->film;
}

/**
 * Have no news of videos.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_video_news(const Page* p) { return false; }

/**
 * Keep what pages are told of the settings of the system.
 * @param b (Browser*)
 * @param less_motion (bool)
 * @param more_contrast (bool)
 * @return (void)
 */
void browser_set_comfort(Browser* b, bool less_motion, bool more_contrast) {
    fake.less_motion   = less_motion;
    fake.more_contrast = more_contrast;
}

/**
 * Keep whether pages are to spare the battery.
 * @param b (Browser*)
 * @param on (bool)
 * @return (void)
 */
void browser_spare(Browser* b, bool on) { fake.spares = on; }

/**
 * Do nothing: no script waits for game controllers.
 * @param p (Page*)
 * @return (void)
 */
void page_pads_look(Page* p) {}

/**
 * Take the pointer from the page.
 * @param p (Page*)
 * @return (bool)
 */
bool page_take_pointer(Page* p) {
    bool was  = p->locked;
    p->locked = false;
    return was;
}

/**
 * Record whether the page has focus.
 * @param p (Page*)
 * @param f (bool)
 * @return (void)
 */
void page_focus(Page* p, bool f) {
    bool blurred = !f && p->focused;
    fake.focused = p->focused = f;
    if (!f && page_take_pointer(p))
        p->h.pointer_lock(p->h.ud, false);
    if ((f && fake.closes_focused) || (blurred && fake.closes_blurred) || fake.closer == p)
        p->h.close(p->h.ud);
}

/**
 * Ask the host in a dialog when fake.holds is set.
 * @param p (Page*)
 * @return (bool)
 */
bool page_may_leave(Page* p) {
    return !fake.holds || p->h.dialog(p->h.ud, 3, S(""), S(""), NULL) != 0;
}

/**
 * Log that files were chosen.
 * @param p (Page*)
 * @param in (Element*)
 * @param v (const Str*)
 * @param n (int)
 * @return (void)
 */
void page_set_files(Page* p, Element* in, const Str* v, int n) { log_("files"); }

/**
 * Report the first of 7 matches, or no match for "none".
 * @param p (Page*)
 * @param s (Str)
 * @param fwd (bool)
 * @param mc (bool)
 * @param ix (int*)
 * @return (int)
 */
int page_find(Page* p, Str s, bool fwd, bool mc, int* ix) {
    int n = str_eq(s, S("none")) ? 0 : 7;
    *ix   = n ? 1 : 0;
    return n;
}

int fake_find_count = -1;
bool fake_find_busy;

/**
 * Say what a test wants to be known of a search that goes on by itself.
 * @param p (Page*)
 * @param ix (int*)
 * @param busy (bool*)
 * @return (int)
 */
int page_find_count(Page* p, int* ix, bool* busy) {
    *ix   = fake_find_count > 0;
    *busy = fake_find_busy;
    return fake_find_count;
}

/**
 * Log that the search ended.
 * @param p (Page*)
 * @return (void)
 */
void page_find_clear(Page* p) { log_("findclear"); }

/**
 * No page here has a text that could be marked.
 * @param p (Page*)
 * @param m (const PageMark*)
 * @param n (size_t)
 * @param show (int)
 * @return (int)
 */
int page_marks_set(Page* p, const PageMark* m, size_t n, int show) { return 0; }

/**
 * Nothing is ever selected here.
 * @param p (Page*)
 * @param text (Buf*)
 * @param before (Buf*)
 * @param after (Buf*)
 * @return (bool)
 */
bool page_mark_selection(Page* p, Buf* text, Buf* before, Buf* after) { return false; }

/**
 * No page here comes from a server.
 * @param p (const Page*)
 * @return (int)
 */
int page_answered(const Page* p) { return 0; }

/**
 * No page here shows a PDF file.
 * @param p (Page*)
 * @param out (Buf*)
 * @return (bool)
 */
bool page_pdf(Page* p, Buf* out) { return false; }

/**
 * Answer every script with undefined.
 * @param p (Page*)
 * @param js (Str)
 * @param r (Buf*)
 * @return (void)
 */
void page_eval(Page* p, Str js, Buf* r) { buf_puts(r, S("undefined")); }

/**
 * Return false without a call: there is no realm.
 * @param p (Page*)
 * @param fn (void (*)(Page* p, JSContext* cx, void* ud))
 * @param ud (void*)
 * @return (bool)
 */
bool page_call(Page* p, void (*fn)(Page* p, JSContext* cx, void* ud), void* ud) { return false; }

static bool g_webgpu_given;

/**
 * Offer no WebGPU, there are no pages to have it; note whether it would be.
 * @param on (bool)
 * @return (void)
 */
void web_use_webgpu(bool on) { g_webgpu_given = on; }

/**
 * Listen to no documents.
 * @param b (Browser*)
 * @param h (const DocumentHooks*)
 * @return (void)
 */
void browser_set_document_hooks(Browser* b, const DocumentHooks* h) {}

/**
 * Find no page by its number.
 * @param b (Browser*)
 * @param serial (u32)
 * @return (Page*) NULL
 */
Page* browser_page(Browser* b, u32 serial) { return NULL; }

/**
 * Return 0: pages have no numbers.
 * @param p (const Page*)
 * @return (u32)
 */
u32 page_serial(const Page* p) { return 0; }

/**
 * Tell that no page shows an error.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_failed(const Page* p) { return false; }

/**
 * Drop a sheet.
 * @param p (Page*)
 * @param s (struct Sheet*)
 * @param user (bool)
 * @return (void)
 */
void page_inject_sheet(Page* p, struct Sheet* s, bool user) {}

/**
 * Tell that no page rests.
 * @param p (Page*)
 * @return (bool)
 */
bool page_rests(Page* p) { return false; }

/**
 * Tell that no page keeps the pace of its timers.
 * @param p (Page*)
 * @return (bool)
 */
bool page_keeps_pace(Page* p) { return false; }

/**
 * Return the page: there are no frames.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_top(Page* p) { return p; }

/**
 * Leave the style as it is.
 * @param p (Page*)
 * @return (void)
 */
void page_update_style(Page* p) {}

/**
 * Return NULL: there is no realm.
 * @param p (Page*)
 * @return (Web*)
 */
Web* page_web(Page* p) { return NULL; }

/**
 * Wrap no node.
 * @param w (Web*)
 * @param n (Node*)
 * @return (JSValue)
 */
JSValue web_wrap_node(Web* w, Node* n) { return JS_NULL; }

/**
 * Return the document of the current entry, which is empty unless it is a page of ours.
 * @param p (Page*)
 * @return (Document*)
 */
Document* page_document(Page* p) { return p->doc; }

/**
 * Return the number of the document of a page.
 * @param p (const Page*)
 * @return (u32)
 */
u32 page_document_id(const Page* p) { return p->doc_id; }

/**
 * Have a page show the document with a number again.
 * @param p (Page*)
 * @param id (u32)
 * @return (void)
 */
void fake_show_document(Page* p, u32 id) { p->doc_id = id; }

int fake_nsheets;

/**
 * Record the number of rules in the first sheet.
 * @param p (Page*)
 * @param scope (Node*)
 * @param s (Sheet* const*)
 * @param n (int)
 * @return (void)
 */
void page_set_adopted_sheets(Page* p, Node* scope, Sheet* const* s, int n) {
    fake_nsheets = n > 0 ? sheet_nrules(s[0]) : 0;
}

/**
 * Return NULL: there is no layout.
 * @param p (Page*)
 * @return (Layout*)
 */
Layout* page_layout(Page* p) { return NULL; }

/**
 * Return NULL: no element has focus.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_focused(Page* p) { return NULL; }

/**
 * Return the page itself: it has no frames.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_with_focus(Page* p) { return p; }

/**
 * Do nothing: there is no selection.
 * @param p (Page*)
 * @param start (DomPoint)
 * @param end (DomPoint)
 * @param out (Buf*)
 * @return (void)
 */
void page_selection_text(Page* p, DomPoint start, DomPoint end, Buf* out) {}

/**
 * Do nothing: there is no selection.
 * @param p (Page*)
 * @param a (DomPoint*)
 * @param f (DomPoint*)
 * @return (void)
 */
void page_selection(Page* p, DomPoint* a, DomPoint* f) {}

/**
 * Return NULL: there is no script engine.
 * @param b (Browser*)
 * @return (JSRuntime*)
 */
JSRuntime* browser_runtime(Browser* b) { return NULL; }

/**
 * Log that resting documents were dropped.
 * @param b (Browser*)
 * @return (void)
 */
void browser_drop_resting(Browser* b) { log_("droprest"); }

/**
 * Note that made-up values are drawn anew.
 * @param b (Browser*)
 * @return (void)
 */
void browser_mask_anew(Browser* b) { log_("mask"); }

/**
 * Do nothing: the fake runs no script.
 * @param rt (JSRuntime*)
 * @return (JSRuntime*)
 */
JSRuntime* web_rt_use(JSRuntime* rt) { return NULL; }

/**
 * Log that site data was cleared.
 * @param rt (JSRuntime*)
 * @param net (Net*)
 * @return (void)
 */
void web_clear_site_data(JSRuntime* rt, Net* net) { log_("clearsites"); }

/**
 * Log that the data of a site was cleared, and say that there was some.
 * @param rt (JSRuntime*)
 * @param net (Net*)
 * @param site (Str)
 * @param drop (bool)
 * @return (u64)
 */
u64 web_site_data(JSRuntime* rt, Net* net, Str site, bool drop) {
    if (drop)
        log_("clearsite");
    return 2048;
}

/**
 * Say, after a while, that a site has stored something.
 * @param profile (Str)
 * @param serial (u32)
 * @param site (Str)
 * @return (u64)
 */
u64 web_site_size(Str profile, u32 serial, Str site) {
    os_sleep(150);
    return 2048;
}

/**
 * Return false: there is no caret.
 * @param p (Page*)
 * @param r (Rect*)
 * @return (bool)
 */
bool page_caret_rect(Page* p, Rect* r) {
    *r = (Rect){0, 0, 1, 18};
    return fake.caret;
}

/**
 * Engine: tell whether a link is being dragged.
 * @param p (Page*)
 * @param url (Buf*)
 * @return (bool)
 */
bool page_dragged_link(Page* p, Buf* url) {
    if (!p->dragged)
        return false;
    buf_puts(url, str_c(p->dragged));
    return true;
}

/**
 * Engine: append what is being dragged.
 * @param p (Page*)
 * @param text (Buf*)
 * @return (bool)
 */
bool page_dragged_text(Page* p, Buf* text) { return page_dragged_link(p, text); }

/**
 * Engine: end the drag of a link.
 * @param p (Page*)
 * @return (void)
 */
void page_drag_stop(Page* p) { p->dragged = NULL; }

/**
 * Engine: tell whether an element is in fullscreen.
 * @param p (Page*)
 * @return (bool)
 */
bool page_fullscreen(Page* p) { return p->fullscreen; }

/**
 * Note that the page is not in fullscreen any more.
 * @param p (Page*)
 * @return (void)
 */
void page_leave_fullscreen(Page* p) { p->fullscreen = false; }

/**
 * Log a drag phase and return whether the page takes the drop.
 * @param p (Page*)
 * @param m (const MouseInfo*)
 * @param phase (int)
 * @param paths (const Str*)
 * @param n (int)
 * @param text (Str)
 * @return (bool)
 */
bool page_drag(Page* p, const MouseInfo* m, int phase, const Str* paths, int n, Str text) {
    log_(phase == 0 ? "drag:over" : phase == 1 ? "drag:left" : "drag:drop");
    return fake.takes_drop && phase != 1;
}

/**
 * Do nothing: there are no elements.
 * @param p (Page*)
 * @param e (Element*)
 * @param v (bool)
 * @return (void)
 */
void page_set_focus(Page* p, Element* e, bool v) {}

/**
 * Return NULL: there are no frames.
 * @param e (Element*)
 * @return (Page*)
 */
Page* page_of_frame(Element* e) { return NULL; }

/**
 * Return 0: there are no frames.
 * @param p (Page*)
 * @return (int)
 */
int page_nframes(Page* p) { return 0; }

/**
 * Return NULL: there are no frames.
 * @param p (Page*)
 * @param i (int)
 * @return (Page*)
 */
Page* page_frame(Page* p, int i) { return NULL; }

FakePermits fake_permits;

/**
 * Return when the user last did something in a page, as the test says.
 * @param p (Page*)
 * @return (f64)
 */
f64 page_last_activation(Page* p) { return fake_permits.activation; }

/**
 * Note an answer.
 * @param p (Page*)
 * @param ticket (u32)
 * @param granted (u32)
 * @return (void)
 */
void page_answer(Page* p, u32 ticket, u32 granted) {
    fake_permits.answers++;
    fake_permits.ticket  = ticket;
    fake_permits.granted = granted;
}

/**
 * Count the news that answers have changed.
 * @param p (Page*)
 * @return (void)
 */
void page_permissions_changed(Page* p) { fake_permits.changes++; }

/**
 * Note a position.
 * @param p (Page*)
 * @param f (const GeoFix*)
 * @return (void)
 */
void page_located(Page* p, const GeoFix* f) {
    fake_permits.places++;
    fake_permits.fix = *f;
}

/**
 * Note what became of a notification.
 * @param p (Page*)
 * @param id (u32)
 * @param e (NoticeEvent)
 * @return (void)
 */
void page_noticed(Page* p, u32 id, NoticeEvent e) {
    fake_permits.notices++;
    fake_permits.notice = id;
    fake_permits.event  = e;
}

/**
 * Note what may no longer be recorded.
 * @param p (Page*)
 * @param what (u32)
 * @return (void)
 */
void page_stop_capture(Page* p, u32 what) {
    fake_permits.stops++;
    fake_permits.stopped = what;
}

/**
 * Do nothing: there is no layout.
 * @param p (Page*)
 * @param e (Element*)
 * @param b (Str)
 * @param i (Str)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_into_view(Page* p, Element* e, Str b, Str i, bool smooth) {}

/**
 * Return the origin.
 * @param p (Page*)
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
void page_scroll_pos(Page* p, f32* x, f32* y) { *x = *y = 0; }

/**
 * Return the size the shell gave the page.
 * @param p (Page*)
 * @param w (f32*)
 * @param h (f32*)
 * @param dpr (f32*) or NULL
 * @return (void)
 */
void page_viewport(Page* p, f32* w, f32* h, f32* dpr) {
    *w = (f32)p->w;
    *h = (f32)p->hgt;
    if (dpr)
        *dpr = p->dpr;
}

/**
 * Do nothing: there are no pictures.
 * @param p (Page*)
 * @param source (Page*)
 * @return (void)
 */
void page_set_source(Page* p, Page* source) {}

/**
 * What a page waits for: a made-up one never says (page_pending).
 * @param top (Page*)
 * @param out (Buf*)
 * @return (void)
 */
void page_pending(Page* top, Buf* out) {}

/**
 * Return the state of a document that is all there.
 * @param p (Page*)
 * @return (Str)
 */
Str page_ready_state(Page* p) { return S("complete"); }

/**
 * Do nothing: there is nothing to scroll.
 * @param p (Page*)
 * @param x (f32)
 * @param y (f32)
 * @param smooth (bool)
 * @return (void)
 */
void page_scroll_to(Page* p, f32 x, f32 y, bool smooth) {}

/**
 * Do nothing: the pointer stays free.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_set_pointer_capture(Page* p, Element* e) {}

/**
 * Return NULL: no script has a node.
 * @param v (JSValue)
 * @return (Node*)
 */
Node* web_unwrap_node(JSValue v) { return NULL; }

/**
 * Do nothing: there are no fields.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_control_text_changed(Page* p, Element* e) {}

/**
 * Do nothing: there are no scripts.
 * @param p (Page*)
 * @param state (JSValue)
 * @param url (Str)
 * @param replace (bool)
 * @return (void)
 */
void page_push_state(Page* p, JSValue state, Str url, bool replace) {}

/**
 * Do nothing: there are no canvases.
 * @param p (Page*)
 * @param c (Element*)
 * @param s (Surface*)
 * @return (void)
 */
void page_set_canvas(Page* p, Element* c, Surface* s) {}

/**
 * Do nothing: there are no canvases.
 * @param p (Page*)
 * @param c (Element*)
 * @return (void)
 */
void page_canvas_changed(Page* p, Element* c) {}

/**
 * Refuse: nothing can be printed here.
 * @param p (Page*)
 * @param set (const PrintSetup*)
 * @return (bool)
 */
bool page_print_begin(Page* p, const PrintSetup* set) { return false; }

/**
 * Return false: nothing is loading.
 * @param p (Page*)
 * @return (bool)
 */
bool page_print_loading(Page* p) { return false; }

/**
 * Return 0: there are no sheets.
 * @param p (Page*)
 * @param set (const PrintSetup*)
 * @return (int)
 */
int page_print_layout(Page* p, const PrintSetup* set) { return 0; }

/**
 * Return false: there is no such sheet.
 * @param p (Page*)
 * @param i (int)
 * @param w (f32*)
 * @param h (f32*)
 * @return (bool)
 */
bool page_print_sheet(Page* p, int i, f32* w, f32* h) { return false; }

/**
 * Do nothing: there are no sheets.
 * @param p (Page*)
 * @param i (int)
 * @param target (Surface*)
 * @return (void)
 */
void page_print_paint(Page* p, int i, Surface* target) {}

/**
 * Refuse: there are no sheets.
 * @param p (Page*)
 * @param wanted (const bool*)
 * @param out (Buf*)
 * @return (bool)
 */
bool page_print_pdf(Page* p, const bool* wanted, Buf* out) { return false; }

/**
 * Refuse: there are no sheets.
 * @param p (Page*)
 * @param wanted (const bool*)
 * @param budget (f64)
 * @param out (Buf*)
 * @return (int)
 */
int page_print_pdf_step(Page* p, const bool* wanted, f64 budget, Buf* out) { return -1; }

/**
 * Do nothing: nothing is written.
 * @param p (Page*)
 * @return (void)
 */
void page_print_pdf_stop(Page* p) {}

/**
 * Do nothing: nothing is printed.
 * @param p (Page*)
 * @return (void)
 */
void page_print_end(Page* p) {}

/**
 * Do nothing: pages never wait here.
 * @param p (Page*)
 * @param on (bool)
 * @return (void)
 */
void page_set_beside(Page* p, bool on) {}

/**
 * Do nothing: painting is a color.
 * @param p (Page*)
 * @return (void)
 */
void page_mark_dirty(Page* p) {}

/**
 * Return NULL: internal pages are only markup here.
 * @param p (Page*)
 * @return (const Url*)
 */
const Url* page_url(Page* p) { return NULL; }

/**
 * Return NULL: no page is a frame.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_parent(Page* p) { return NULL; }

/**
 * Return the origin of a page.
 * @param p (Page*)
 * @return (Str)
 */
Str page_origin(Page* p) { return S("null"); }

/**
 * Return NULL: there is no style.
 * @param p (Page*)
 * @return (StyleEngine*)
 */
StyleEngine* page_style(Page* p) { return NULL; }

/**
 * Return no picture.
 * @param p (Page*)
 * @param img (Element*)
 * @param nw (int*)
 * @param nh (int*)
 * @param complete (bool*) or NULL
 * @param broken (bool*) or NULL
 * @return (Surface*)
 */
Surface* page_image_surface(Page* p, Element* img, int* nw, int* nh, bool* complete, bool* broken) {
    *nw = *nh = 0;
    return NULL;
}

/**
 * Return no address.
 * @param p (Page*)
 * @param img (Element*)
 * @return (Str)
 */
Str page_image_src(Page* p, Element* img) { return S(""); }

/**
 * No picture of the tests is partly transparent.
 * @param img (Element*)
 * @return (Surface*)
 */
Surface* page_image_straight(Element* img) { return NULL; }

/**
 * Pictures of the tests are all of the page's own origin.
 * @param img (Element*)
 * @return (bool)
 */
bool page_image_foreign(Element* img) { return false; }

/**
 * The page side of things, for tests
 * @param p (Page*)
 * @return (const PageHost*)
 */
const PageHost* fake_host(Page* p) { return &p->h; }

/**
 * Return the markup of the page; valid until it changes.
 * @param p (Page*)
 * @return (Str)
 */
Str fake_html(Page* p) { return buf_str(&p->html); }

/**
 * Return the size the shell gave the page.
 * @param p (Page*)
 * @param w (int*)
 * @param h (int*)
 * @param dpr (f32*)
 * @return (void)
 */
void fake_size(Page* p, int* w, int* h, f32* dpr) {
    *w   = p->w;
    *h   = p->hgt;
    *dpr = p->dpr;
}
#ifndef FAKE_ENGINE_NO_MAIN
/**
 * Do nothing; lets this file link as a program of its own.
 * @return (int)
 */
__attribute__((weak)) int main(void) { return 0; }
#endif

/**
 * Follow whether anybody sees the page.
 * @param p (Page*)
 * @param shown (bool)
 * @return (void)
 */
void page_show(Page* p, bool shown) { p->hidden = !shown; }

/**
 * Tell what page_show was told.
 * @param p (Page*)
 * @return (bool)
 */
bool fake_hidden(Page* p) { return p->hidden; }

/**
 * Let a page sleep unless it holds or loads.
 * @param p (Page*)
 * @return (bool)
 */
bool page_may_sleep(Page* p) { return !fake.holds && p->due == INFINITY; }

/**
 * Tell whether the test has said that the user typed something.
 * @param p (Page*)
 * @return (bool)
 */
bool page_typed(Page* p) { return fake.typed; }

/**
 * Free a page but for its history.
 * @param p (Page*)
 * @return (PageState*)
 */
PageState* page_sleep(Page* p) {
    PageState* s = xcalloc(1, sizeof *s);
    s->at        = p->at;
    for (size_t i = 0; i < p->hist.n; i++)
        vec_push(&s->hist, p->hist.p[i]);
    p->hist.n = 0;
    page_free(p);
    fake.states++;
    return s;
}

/**
 * Show in a new page what one that slept showed.
 * @param p (Page*)
 * @param s (PageState*)
 * @return (void)
 */
void page_wake(Page* p, PageState* s) {
    for (size_t i = 0; i < s->hist.n; i++)
        vec_push(&p->hist, s->hist.p[i]);
    s->hist.n = 0;
    p->at     = s->at;
    page_state_free(s);
    show(p);
}

/**
 * Tell whether the test has said that the user typed something.
 * @param s (const PageState*) or NULL
 * @return (bool)
 */
bool page_state_typed(const PageState* s) { return s && fake.typed; }

/**
 * Free a state; may be NULL.
 * @param s (PageState*)
 * @return (void)
 */
void page_state_free(PageState* s) {
    if (!s)
        return;
    for (size_t i = 0; i < s->hist.n; i++)
        free(s->hist.p[i]);
    vec_free(&s->hist);
    free(s);
    fake.states--;
}

/**
 * List the last cap addresses of a history; entry i was scrolled by 10 i.
 * @param h (char**)
 * @param n (int)
 * @param cur (int)
 * @param out (PageStop*)
 * @param cap (int)
 * @param at (int*)
 * @return (int)
 */
static int list_stops(char** h, int n, int cur, PageStop* out, int cap, int* at) {
    int from = MAX(0, n - cap);
    *at      = cur - from;
    for (int i = from; i < n; i++)
        out[i - from] = (PageStop){str_c(h[i]), 0, (f32)i * 10};
    return n - from;
}

int fake_refused;

/**
 * Return how often a site has refused in a row, as the test says.
 * @param p (const Page*)
 * @return (int)
 */
int page_refused(const Page* p) { return fake_refused; }

/**
 * List the history of a page.
 * @param p (Page*)
 * @param out (PageStop*)
 * @param cap (int)
 * @param at (int*)
 * @return (int)
 */
int page_trail(Page* p, PageStop* out, int cap, int* at) {
    return list_stops(p->hist.p, (int)p->hist.n, p->at, out, cap, at);
}

/**
 * List the history of a page that sleeps.
 * @param s (const PageState*)
 * @param out (PageStop*)
 * @param cap (int)
 * @param at (int*)
 * @return (int)
 */
int page_state_trail(const PageState* s, PageStop* out, int cap, int* at) {
    return list_stops(s->hist.p, (int)s->hist.n, s->at, out, cap, at);
}

/**
 * Leave a page nothing but its current place.
 * @param p (Page*)
 * @return (void)
 */
void page_trail_erase(Page* p) {
    for (int i = 0; i < (int)p->hist.n; i++)
        if (i != p->at)
            free(p->hist.p[i]);
    p->hist.p[0] = p->hist.p[p->at];
    p->hist.n    = 1;
    p->at        = 0;
}

/**
 * Leave a sleeping page nothing but its current place.
 * @param s (PageState*)
 * @return (void)
 */
void page_state_trail_erase(PageState* s) {
    for (int i = 0; i < (int)s->hist.n; i++)
        if (i != s->at)
            free(s->hist.p[i]);
    s->hist.p[0] = s->hist.p[s->at];
    s->hist.n    = 1;
    s->at        = 0;
}

/**
 * Make a state from a history.
 * @param b (Browser*)
 * @param stops (const PageStop*)
 * @param n (int)
 * @param at (int)
 * @return (PageState*)
 */
PageState* page_state_new(Browser* b, const PageStop* stops, int n, int at) {
    PageState* s = xcalloc(1, sizeof *s);
    s->at        = at;
    for (int i = 0; i < n; i++)
        vec_push(&s->hist, str_dupz(stops[i].url));
    fake.states++;
    return s;
}

/**
 * No page has a form that is not sent.
 * @param top (const Page*)
 * @return (bool)
 */
bool page_tells(const Page* top) { return false; }

/**
 * No page has a sign-in form.
 * @param top (Page*)
 * @param out (LoginSpot*)
 * @return (bool)
 */
bool page_login_at(Page* top, LoginSpot* out) {
    *out = (LoginSpot){0};
    return false;
}

/**
 * No page has a field to give the focus to.
 * @param top (Page*)
 * @return (bool)
 */
bool page_login_seek(Page* top) { return false; }

/**
 * Fill nothing.
 * @param top (Page*)
 * @param s (const LoginSpot*)
 * @param user (Str)
 * @param pass (Str)
 * @param fresh (bool)
 * @return (LoginFilled)
 */
LoginFilled page_login_fill(Page* top, const LoginSpot* s, Str user, Str pass, bool fresh) {
    return FILLED_NOTHING;
}

/**
 * Fill no one-time code.
 * @param top (Page*)
 * @param s (const LoginSpot*)
 * @param code (Str)
 * @return (LoginFilled)
 */
LoginFilled page_code_fill(Page* top, const LoginSpot* s, Str code) { return FILLED_NOTHING; }

/**
 * Paste no one-time code.
 * @param top (Page*)
 * @param s (const LoginSpot*)
 * @param code (Str)
 * @param whole (Str)
 * @return (bool)
 */
bool page_code_paste(Page* top, const LoginSpot* s, Str code, Str whole) { return false; }

/**
 * Tell whether the test says that the focus is in a field for a one-time code.
 * @param top (Page*)
 * @return (bool)
 */
bool page_writes_code(Page* top) { return fake.code; }

/**
 * No sign-in ever works.
 * @param top (Page*)
 * @param s (const LoginSent*)
 * @return (LoginResult)
 */
LoginResult page_login_result(Page* top, const LoginSent* s) { return LOGIN_REFUSED; }

/**
 * No page waits for an answer about spelling.
 * @param p (Page*)
 * @param ticket (u32)
 * @param bad (const SpellSpan*)
 * @param n (size_t)
 * @return (bool)
 */
bool page_spelled(Page* p, u32 ticket, const SpellSpan* bad, size_t n) { return false; }

/**
 * Check nothing again.
 * @param p (Page*)
 * @return (void)
 */
void page_spell_again(Page* p) {}

/**
 * Correct nothing.
 * @param p (Page*)
 * @param word (Str)
 * @return (void)
 */
void page_spell_fix(Page* p, Str word) {}

/**
 * No page has a field for an address or a card.
 * @param top (Page*)
 * @param out (FillSpot*)
 * @return (bool)
 */
bool page_fill_at(Page* top, FillSpot* out) {
    *out = (FillSpot){0};
    return false;
}

/**
 * Fill no field.
 * @param top (Page*)
 * @param s (const FillSpot*)
 * @param values (const Str[FILL__N])
 * @return (int)
 */
int page_fill(Page* top, const FillSpot* s, const Str values[FILL__N]) { return 0; }

PickerHabits picker_habits = {0};

/**
 * Return what a page plays, to be changed.
 * @param p (Page*)
 * @return (AvInfo*)
 */
AvInfo* fake_media(Page* p) { return &p->av; }

/**
 * Return the page that a player belongs to.
 * @param e (const Element*)
 * @return (Page*)
 */
static Page* player_page(const Element* e) {
    return (Page*)(uintptr_t)((const char*)e - offsetof(Page, player));
}

/**
 * Return what plays in a page, or NULL.
 * @param p (Page*)
 * @param in (Page**) may be NULL
 * @return (Element*)
 */
Element* page_media(Page* p, Page** in) {
    if (in)
        *in = p;
    return p->av.video || p->av.audio ? &p->player : NULL;
}

/**
 * Say what a page plays.
 * @param p (Page*)
 * @param out (AvInfo*)
 * @param e (Element**) may be NULL
 * @return (bool)
 */
bool page_media_info(Page* p, AvInfo* out, Element** e) {
    Element* on = page_media(p, NULL);
    if (e)
        *e = on;
    *out = p->av;
    return on != NULL;
}

/**
 * Do something with what a page plays.
 * @param p (Page*)
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void page_media_do(Page* p, AvDo what, f64 v) {
    if (page_media(p, NULL))
        web_av_do(&p->player, (AvDo)(what & ~AV_BY_KEY), v);
}

/**
 * Tell whether something in a page is heard or in the small window.
 * @param p (Page*)
 * @return (bool)
 */
bool page_media_live(Page* p) { return page_media(p, NULL) && (p->av.pip || !p->av.paused); }

/**
 * Tell whether a player is one of the page.
 * @param p (Page*)
 * @param e (const Element*)
 * @return (bool)
 */
bool page_media_has(Page* p, const Element* e) { return e == &p->player; }

/**
 * Tell what a player does.
 * @param e (Element*)
 * @param out (AvInfo*)
 * @return (bool)
 */
bool web_av_info(Element* e, AvInfo* out) {
    *out = player_page(e)->av;
    return true;
}

/**
 * Free the picture of a frame.
 * @param f (MediaFrame*)
 * @return (void)
 */
static void drop_frame(MediaFrame* f) { surface_free(f->s); }

/**
 * Play, pause, seek, and go into the small window and back.
 * @param e (Element*)
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void web_av_do(Element* e, AvDo what, f64 v) {
    Page* p    = player_page(e);
    AvInfo* av = &p->av;
    if (what == AV_TOGGLE || what == AV_PAUSE || what == AV_PLAY)
        av->paused = what == AV_PAUSE || (what == AV_TOGGLE && !av->paused);
    else if (what == AV_STOP)
        av->paused = true;
    else if (what == AV_SEEK || what == AV_SKIP)
        av->time = CLAMP(what == AV_SEEK ? v : av->time + v, 0, av->duration);
    else if (what == AV_VOLUME)
        av->volume = CLAMP(v, 0, 1);
    else if (what == AV_RATE && v != 0)
        av->rate = v;
    else if (what == AV_LOOP)
        av->loop = v > 0;
    else if (what == AV_PIP && av->pip != (v < 0 ? !av->pip : v > 0)) {
        av->pip       = !av->pip;
        Surface* s    = av->pip ? surface_new(64, 36) : NULL;
        MediaFrame* f = av->pip ? xcalloc(1, sizeof *f) : NULL;
        if (f)
            *f = (MediaFrame){.refs = 1, .s = s, .w = av->w, .h = av->h, .release = drop_frame};
        p->h.pip(p->h.ud, e, f);
        media_frame_unref(f);
    }
    p->h.media(p->h.ud);
}

/**
 * Do nothing: pages do not hear of the size of the small window.
 * @param e (Element*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void web_av_pip_size(Element* e, int w, int h) {}

/**
 * No page waits for a passkey.
 * @param page (Page*)
 * @param token (u32)
 * @param r (const AuthnAnswer*)
 * @return (void)
 */
void page_authn_done(Page* page, u32 token, const AuthnAnswer* r) {}

/**
 * Do nothing: there are no service workers.
 * @param b (Browser*)
 * @param h (const ServiceHooks*)
 * @return (void)
 */
void browser_set_service_hooks(Browser* b, const ServiceHooks* h) {}

/**
 * Return INFINITY: nothing is due.
 * @param b (Browser*)
 * @return (f64)
 */
f64 browser_service_step(Browser* b) { return INFINITY; }

/**
 * Return false: no service worker showed it.
 * @param b (Browser*)
 * @param id (u32)
 * @param e (NoticeEvent)
 * @return (bool)
 */
bool browser_service_noticed(Browser* b, u32 id, NoticeEvent e) { return false; }

/**
 * Count: the answers to sites have changed.
 * @param b (Browser*)
 * @return (void)
 */
void browser_service_permits(Browser* b) { fake_permits.services++; }

/**
 * Stand in for browser_use_processes.
 * @param b (Browser*)
 * @param on (bool)
 * @return (void)
 */
void browser_use_processes(Browser* b, bool on) {}

/**
 * Stand in for browser_split_frames.
 * @param b (Browser*)
 * @param on (bool)
 * @return (void)
 */
void browser_split_frames(Browser* b, bool on) {}

/**
 * Stand in for page_join_frames.
 * @param p (Page*)
 * @param on (bool)
 * @return (void)
 */
void page_join_frames(Page* p, bool on) {}

/**
 * Stand in for page_browser.
 * @param p (Page*)
 * @return (Browser*) NULL
 */
Browser* page_browser(Page* p) { return NULL; }

/**
 * Stand in for page_document_put.
 * @param p (Page*)
 * @param html (Str)
 * @return (void)
 */
void page_document_put(Page* p, Str html) {}

/**
 * Stand in for page_opener.
 * @param p (Page*)
 * @return (Page*) NULL
 */
Page* page_opener(Page* p) { return NULL; }

/**
 * Stand in for renderer_nest.
 * @param what (HostTopic)
 * @param more (bool (*)(void))
 * @return (void)
 */
void renderer_nest(HostTopic what, bool (*more)(void)) {}

/**
 * Stand in for page_context_table.
 * @param top (Page*)
 * @return (Element*) NULL
 */
Element* page_context_table(Page* top) { return NULL; }

/**
 * Stand in for page_host_call.
 * @param p (Page*)
 * @param what (HostTopic)
 * @param bytes (Str)
 * @param acted (bool)
 * @param out (Buf*)
 * @return (bool) false: no page is in a renderer
 */
bool page_host_call(Page* p, HostTopic what, Str bytes, bool acted, Buf* out) { return false; }

/**
 * Stand in for page_host_wait.
 * @param p (Page*) not used
 * @param what (HostTopic) not used
 * @param bytes (Str) not used
 * @param acted (bool) not used
 * @param ms (int) not used
 * @param out (Buf*) not used
 * @return (bool) false
 */
bool page_host_wait(Page* p, HostTopic what, Str bytes, bool acted, int ms, Buf* out) {
    return false;
}

/**
 * Stand in for page_host_ask.
 * @param p (Page*)
 * @param what (HostTopic)
 * @param bytes (Str)
 * @param out (Buf*)
 * @return (bool) false: this is no renderer
 */
bool page_host_ask(Page* p, HostTopic what, Str bytes, Buf* out) { return false; }

/**
 * Stand in for ext_far_said.
 * @param top (Page*)
 * @param bytes (Str)
 * @param out (Buf*)
 * @return (void)
 */
void ext_far_said(Page* top, Str bytes, Buf* out) {}

/**
 * Stand in for page_player_info.
 * @param p (Page*)
 * @param e (Element*)
 * @param out (AvInfo*)
 * @return (bool)
 */
bool page_player_info(Page* p, Element* e, AvInfo* out) { return e && web_av_info(e, out); }

/**
 * Stand in for page_player_do.
 * @param p (Page*)
 * @param e (Element*)
 * @param what (AvDo)
 * @param v (f64)
 * @return (void)
 */
void page_player_do(Page* p, Element* e, AvDo what, f64 v) { web_av_do(e, what, v); }

/**
 * Stand in for page_pip_size.
 * @param p (Page*)
 * @param e (Element*)
 * @param w (int)
 * @param h (int)
 * @return (void)
 */
void page_pip_size(Page* p, Element* e, int w, int h) { web_av_pip_size(e, w, h); }

/**
 * Stand in for browser_erased.
 * @param b (Browser*)
 * @param site (Str)
 * @return (void)
 */
void browser_erased(Browser* b, Str site) { log_("mask"); }

/**
 * Tell that a page has something to show.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_has_picture(const Page* p) { return true; }

/**
 * Tell that no page is far.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_is_far(const Page* p) { return false; }

/**
 * No page is far here, so there is no renderer to tell.
 * @param p (Page*)
 * @param url (Str)
 * @param name (Str)
 * @return (void)
 */
void page_stand_in(Page* p, Str url, Str name) {}

/**
 * No page is far here.
 * @param p (Page*)
 * @param under (Page*)
 * @param what (ReaderDo)
 * @param look (Str)
 * @return (ReaderGot)
 */
ReaderGot page_reader(Page* p, Page* under, ReaderDo what, Str look) { return READER_NONE; }

/**
 * Tell that every page is in this process.
 * @param p (const Page*)
 * @return (i64)
 */
i64 page_process(const Page* p) { return 0; }

/**
 * Stand in for page_in_frame.
 * @param p (const Page*)
 * @param frame (u32)
 * @return (Page*) NULL
 */
Page* page_in_frame(const Page* p, u32 frame) { return NULL; }

/**
 * Stand in for page_place_in_tab.
 * @param p (const Page*)
 * @param x (f32*)
 * @param y (f32*)
 * @return (void)
 */
void page_place_in_tab(const Page* p, f32* x, f32* y) {}

/**
 * Stand in for page_with_keys.
 * @param p (Page*)
 * @return (Page*)
 */
Page* page_with_keys(Page* p) { return p; }

/**
 * Stand in for page_is_away.
 * @param p (const Page*)
 * @return (bool)
 */
bool page_is_away(const Page* p) { return false; }

/**
 * Stand in for page_frame_processes.
 * @param p (const Page*)
 * @param out (i64*)
 * @param max (int)
 * @return (int) 0: none
 */
int page_frame_processes(const Page* p, i64* out, int max) { return 0; }

/**
 * Stand in for page_place: nothing is shown.
 * @param p (Page*)
 * @param selector (Str)
 * @param out (Rect*)
 * @return (bool)
 */
bool page_spot(Page* p, Str selector, Rect* out) { return false; }

/**
 * Stand in for page_settle.
 * @param p (Page*)
 * @return (void)
 */
void page_settle(Page* p) {}

/**
 * Stand in for page_pick: there is nothing to hide.
 * @param p (Page*)
 * @param x (f32)
 * @param y (f32)
 * @param up (int)
 * @param out (PagePick*)
 * @param selector (Buf*)
 * @return (bool)
 */
bool page_pick(Page* p, f32 x, f32 y, int up, PagePick* out, Buf* selector) { return false; }

/**
 * Tell whether an element fills a page.
 * @param p (Page*)
 * @return (bool)
 */
bool page_filled(Page* p) { return p->fullscreen; }

/**
 * Do nothing: no script stands still.
 * @param b (Browser*)
 * @return (void)
 */
void browser_time_anew(Browser* b) {}

/**
 * Have no sheets.
 * @param p (Page*)
 * @param scope (Node*)
 * @param out (Sheet**)
 * @param cap (int)
 * @return (int)
 */
int page_sheets(Page* p, Node* scope, Sheet** out, int cap) { return 0; }

/**
 * Have no adopted sheets.
 * @param p (Page*)
 * @param scope (Node*)
 * @param out (Sheet**)
 * @param cap (int)
 * @return (int)
 */
int page_adopted_sheets(Page* p, Node* scope, Sheet** out, int cap) { return 0; }

/**
 * Do nothing: there are no sheets.
 * @param p (Page*)
 * @param scope (Node*)
 * @return (void)
 */
void page_sheets_changed(Page* p, Node* scope) {}

/**
 * Return NULL: no element owns a sheet.
 * @param p (Page*)
 * @param s (Sheet*)
 * @return (Element*)
 */
Element* page_sheet_owner(Page* p, Sheet* s) { return NULL; }

/**
 * No field here holds a secret.
 * @param e (Element*)
 * @param label (Str)
 * @return (bool)
 */
bool control_is_secret(Element* e, Str label) { return false; }

/**
 * There is nothing to choose in.
 * @param p (Page*)
 * @param e (Element*)
 * @param want (Str)
 * @return (bool)
 */
bool control_choose(Page* p, Element* e, Str want) { return false; }

/**
 * Do nothing: there is nothing to click.
 * @param p (Page*)
 * @param e (Element*)
 * @return (void)
 */
void page_click(Page* p, Element* e) {}

/**
 * Return true: nothing lies over anything.
 * @param top (Page*)
 * @param x (f32)
 * @param y (f32)
 * @param e (const Element*)
 * @return (bool)
 */
bool page_press_reaches(Page* top, f32 x, f32 y, const Element* e) { return true; }

/**
 * Return false: nothing in these pages can have the focus.
 * @param e (const Element*)
 * @return (bool)
 */
bool aria_focusable(const Element* e) { return false; }

/**
 * Return false: there is no <details>.
 * @param e (const Element*)
 * @return (bool)
 */
bool aria_summary(const Element* e) { return false; }

/**
 * Return NULL: no dialog is open.
 * @param p (Page*)
 * @return (Element*)
 */
Element* aria_modal(Page* p) { return NULL; }

/**
 * Return false: pages load at once.
 * @param p (Page*)
 * @return (bool)
 */
bool page_incomplete(Page* p) { return false; }

/**
 * Return NULL: there are no frames.
 * @param p (Page*)
 * @return (Element*)
 */
Element* page_frame_element(Page* p) { return NULL; }

/**
 * Return no name.
 * @param p (Page*)
 * @return (Str)
 */
Str page_name(Page* p) { return S(""); }

/**
 * Return false: nothing runs scripts.
 * @param p (Page*)
 * @return (bool)
 */
bool page_scripting(Page* p) { return false; }

/**
 * Do nothing: there are no realms.
 * @param p (Page*)
 * @param w (Web*)
 * @param fn (void (*)(Web* w, JSContext* cx, void* ud))
 * @param ud (void*)
 * @return (void)
 */
void page_call_in(Page* p, Web* w, void (*fn)(Web* w, JSContext* cx, void* ud), void* ud) {}

const WebWatch* web_watch;

/**
 * Return NULL: there are no realms.
 * @param w (Web*)
 * @return (JSContext*)
 */
JSContext* web_context(Web* w) { return NULL; }

/**
 * Return NULL: there are no isolated worlds.
 * @param w (Web*)
 * @param key (const void*)
 * @param eval (bool)
 * @return (Web*)
 */
Web* web_world(Web* w, const void* key, bool eval) { return NULL; }

/**
 * Find no listeners.
 * @param v (JSValue)
 * @param fn (void (*)(void* ud, const WebHeard* h))
 * @param ud (void*)
 * @return (void)
 */
void web_each_listener(JSValue v, void (*fn)(void* ud, const WebHeard* h), void* ud) {}

/**
 * Do nothing: nothing can be selected.
 * @param p (Page*)
 * @param anchor (DomPoint)
 * @param focus (DomPoint)
 * @return (void)
 */
void page_set_selection(Page* p, DomPoint anchor, DomPoint focus) {}

/**
 * Do nothing: there is no selection.
 * @param p (Page*)
 * @param anchor (Rect*)
 * @param focus (Rect*)
 * @return (bool)
 */
bool page_selection_ends(Page* p, Rect* anchor, Rect* focus) {
    *anchor = *focus = fake_end;
    return !rect_empty(fake_end);
}

/**
 * Do nothing: there is no text.
 * @param p (Page*)
 * @param x (f32)
 * @param y (f32)
 * @param out (DomPoint*)
 * @return (bool)
 */
bool page_point_at(Page* p, f32 x, f32 y, DomPoint* out) { return false; }

/**
 * Stand in for page_host_speaks_for.
 * @param p (const Page*)
 * @param url (Str)
 * @return (bool)
 */
bool page_host_speaks_for(const Page* p, Str url) { return false; }

/**
 * Stand in for page_asking_frame.
 * @return (u32) 0: no request is that of a renderer
 */
u32 page_asking_frame(void) { return 0; }

/**
 * Stand in for page_act.
 * @param p (Page*)
 * @param a (const PageActs*)
 * @return (void)
 */
void page_act(Page* p, const PageActs* a) {}

/**
 * Stand in for page_acted.
 * @param p (Page*)
 * @return (void)
 */
void page_acted(Page* p) {}

/**
 * Stand in for page_refers.
 * @param p (Page*)
 * @param from (Str)
 * @return (void)
 */
void page_refers(Page* p, Str from) {}

/**
 * Stand in for page_drags.
 * @param p (Page*)
 * @return (bool) whether a link is being dragged
 */
bool page_drags(Page* p) { return p && p->dragged; }

/**
 * Stand in for page_files_pack.
 * @param paths (const Str*)
 * @param n (int)
 * @param out (Buf*)
 * @return (void)
 */
void page_files_pack(const Str* paths, int n, Buf* out) {}

/**
 * Stand in for page_files_unpack.
 * @param p (Page*)
 * @param input (Element*)
 * @param bytes (Str)
 * @return (void)
 */
void page_files_unpack(Page* p, Element* input, Str bytes) {}

/**
 * Stand in for page_tab_stops.
 * @param top (Page*)
 * @param out (Element**)
 * @param cap (int)
 * @return (int) none
 */
int page_tab_stops(Page* top, Element** out, int cap) { return 0; }

/**
 * Stand in for page_profile.
 * @param p (Page*)
 * @return (bool) false: nothing is recorded
 */
bool page_profile(Page* p) { return false; }

/**
 * Stand in for page_profile_end.
 * @param fn (void (*)(void* ud, const PageRecord* r)) gets nothing
 * @param ud (void*)
 * @return (bool) false: nothing was recorded
 */
bool page_profile_end(void (*fn)(void* ud, const PageRecord* r), void* ud) { return false; }

/**
 * Stand in for page_profile_follow.
 * @param p (const Page*)
 * @return (void)
 */
void page_profile_follow(const Page* p) {}

/**
 * Stand in for web_change_area.
 * @param w (Web*)
 * @param session (bool)
 * @param key (Str)
 * @param value (const Str*)
 * @return (bool) false: there is no storage
 */
bool web_change_area(Web* w, bool session, Str key, const Str* value) { return false; }

/**
 * Stand in for web_clear_area.
 * @param w (Web*)
 * @param session (bool)
 * @return (void)
 */
void web_clear_area(Web* w, bool session) {}

/**
 * Stand in for web_look_area.
 * @param w (Web*)
 * @param session (bool)
 * @param fn (void (*)(void* ud, Str key, Str value)) gets nothing
 * @param ud (void*)
 * @return (bool) false: there is no storage
 */
bool web_look_area(Web* w, bool session, void (*fn)(void* ud, Str key, Str value), void* ud) {
    return false;
}

/**
 * Stand in for web_change_worker.
 * @param w (Web*)
 * @param id (u64)
 * @param what (WebSwWish)
 * @return (bool) false: there is none
 */
bool web_change_worker(Web* w, u64 id, WebSwWish what) { return false; }

/**
 * Stand in for web_drop_cached.
 * @param w (Web*)
 * @param cache (Str)
 * @param id (const u64*)
 * @return (bool) false: there is none
 */
bool web_drop_cached(Web* w, Str cache, const u64* id) { return false; }

/**
 * Stand in for web_drop_db.
 * @param w (Web*)
 * @param name (Str)
 * @param store (const Str*)
 * @param id (const Str*)
 * @return (const char*) NULL: nothing to say
 */
const char* web_drop_db(Web* w, Str name, const Str* store, const Str* id) { return NULL; }

/**
 * Stand in for web_storage_key.
 * @param w (Web*)
 * @param out (Buf*)
 * @return (void)
 */
void web_storage_key(Web* w, Buf* out) {}

/**
 * Stand in for web_look_cached.
 * @param w (Web*)
 * @param cache (Str)
 * @param id (u64)
 * @param body (Buf*)
 * @return (bool) false: there is none
 */
bool web_look_cached(Web* w, Str cache, u64 id, Buf* body) { return false; }

/**
 * Stand in for web_look_caches.
 * @param w (Web*)
 * @param name (const Str*)
 * @param skip (u64)
 * @param most (u32)
 * @param fn (void (*)(void* ud, const WebCacheRow* r))
 * @param ud (void*)
 * @return (void)
 */
void web_look_caches(Web* w, const Str* name, u64 skip, u32 most,
                     void (*fn)(void* ud, const WebCacheRow* r), void* ud) {}

/**
 * Stand in for web_look_dbs.
 * @param w (Web*)
 * @param name (const Str*)
 * @param fn (void (*)(void* ud, const WebDbPart* p))
 * @param ud (void*)
 * @return (void)
 */
void web_look_dbs(Web* w, const Str* name, void (*fn)(void* ud, const WebDbPart* p), void* ud) {}

/**
 * Stand in for web_look_rows.
 * @param w (Web*)
 * @param of (const WebDbPart*)
 * @param skip (u64)
 * @param most (u32)
 * @param fn (void (*)(void* ud, const WebDbRow* r))
 * @param ud (void*)
 * @return (i64) none
 */
i64 web_look_rows(Web* w, const WebDbPart* of, u64 skip, u32 most,
                  void (*fn)(void* ud, const WebDbRow* r), void* ud) {
    return 0;
}

/**
 * Stand in for web_look_workers.
 * @param w (Web*)
 * @param fn (void (*)(void* ud, const WebSwRow* r))
 * @param ud (void*)
 * @return (void)
 */
void web_look_workers(Web* w, void (*fn)(void* ud, const WebSwRow* r), void* ud) {}
