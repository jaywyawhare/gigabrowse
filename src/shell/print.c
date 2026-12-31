#include "kit.h"
#include "os.h"
#include "pages_priv.h"
#include "print.h"
#include "window_priv.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define PATIENCE_MS 8000
#define WRITE_MS 30
#define PT_PX 0.75f

static Printing* current;
static bool nested;

static struct {
    pthread_t thread;
    bool on;
    atomic_bool done;
    PrinterList found;
} asked;

static struct {
    Win* w;
    int cmd;
} later;

/**
 * Write how the user likes to print, as one value of the settings file.
 * @param p (const PrintWish*)
 * @param out (char*) PRINT_WISH_MAX bytes
 * @return (void)
 */
void print_wish_write(const PrintWish* p, char* out) {
    snprintf(out, PRINT_WISH_MAX, "%d %d %d %d %d %.1f %.1f %.1f %.1f %d", p->paper, p->margins,
             p->headers, p->grounds, p->two_sided, (f64)p->margin[0], (f64)p->margin[1],
             (f64)p->margin[2], (f64)p->margin[3], p->on_paper);
}

/**
 * Read what print_wish_write wrote; anything else is left out or brought into range.
 * @param p (PrintWish*)
 * @param s (Str)
 * @return (void)
 */
void print_wish_read(PrintWish* p, Str s) {
    enum { LEAST = 9 };

    f64 v[LEAST + 1] = {0};
    size_t n         = 0;
    for (size_t i = 0; i < s.n && n < ARRAY_LEN(v);) {
        char z[16]     = {0};
        const size_t a = i;
        while (i < s.n && s.p[i] != ' ')
            i++;
        memcpy(z, s.p + a, MIN(i - a, sizeof z - 1));
        v[n] = strtod(z, NULL);
        v[n] = isfinite(v[n]) ? CLAMP(v[n], 0, 500) : 0;
        n += 1;
        i++;
    }
    if (n < LEAST)
        return;
    *p = (PrintWish){.paper     = (u8)MIN(v[0], 255),
                     .margins   = (u8)MIN(v[1], 3),
                     .headers   = v[2] != 0,
                     .grounds   = v[3] != 0,
                     .two_sided = v[4] != 0,
                     .on_paper  = v[9] != 0,
                     .margin    = {(f32)v[5], (f32)v[6], (f32)v[7], (f32)v[8]}};
}

static const PrinterOps* other_ops;

/**
 * Tell whether the paper of the user's country is US Letter.
 * @return (bool)
 */
bool printer_letter(void) {
    static const char* const lands[] = {"-US", "-CA", "-MX", "-PH", "-CO", "-VE", "-CL"};
    char here[64];
    os_locale(here, sizeof here);
    for (size_t i = 0; i < ARRAY_LEN(lands); i++)
        if (strstr(here, lands[i]))
            return true;
    return false;
}

/**
 * Return the printing calls to go through.
 * @return (const PrinterOps*)
 */
const PrinterOps* print_ops(void) { return other_ops ? other_ops : printer_system(); }

/**
 * Put other printing calls in the place of the system's, for tests.
 * @param ops (const PrinterOps*) or NULL
 * @return (void)
 */
void print_set_ops(const PrinterOps* ops) { other_ops = ops; }

/**
 * Free the printers of a list.
 * @param l (PrinterList*)
 * @return (void)
 */
void printers_free(PrinterList* l) {
    for (int i = 0; i < l->n; i++) {
        free(l->p[i].id);
        free(l->p[i].name);
    }
    free(l->p);
    *l = (PrinterList){0};
}

/**
 * Thread: ask the system for its printers.
 * @param ud (void*) the PrinterOps
 * @return (void*)
 */
static void* ask(void* ud) {
    const PrinterOps* ops = ud;
    ops->list(&asked.found);
    atomic_store(&asked.done, true);
    return NULL;
}

/**
 * Begin to look for printers, unless that is going on.
 * @return (void)
 */
static void look_for_printers(void) {
    if (asked.on)
        return;
    atomic_store(&asked.done, false);
    asked.found = (PrinterList){0};
    asked.on    = !pthread_create(&asked.thread, NULL, ask, (void*)(uintptr_t)print_ops());
}

/**
 * Put the printers into the menu of the preview once they are known.
 * @param q (Printing*)
 * @return (f64) when to look again
 */
static f64 take_printers(Printing* q) {
    if (!asked.on || q->seen)
        return INFINITY;
    if (!atomic_load(&asked.done))
        return now_ms() + 50;
    pthread_join(asked.thread, NULL);
    asked.on    = false;
    q->printers = asked.found;
    asked.found = (PrinterList){0};
    PG(print_offer(q));
    return INFINITY;
}

/**
 * PageHost.build_page: build the preview.
 * @param ud (void*) Tab
 * @param pg (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param err (Str)
 * @return (bool)
 */
static bool build(void* ud, Page* pg, Document* d, Str url, Str err) {
    UNUSED(url);
    UNUSED(err);
    Printing* q = ((Tab*)ud)->print;
    if (!q || q->desk)
        return false;
    q->page = pg;
    return print_build(q, pg, d);
}

/**
 * Note what the user wants; print_step does it.
 * @param q (Printing*)
 * @param want (PrintWant)
 * @return (void)
 */
void print_wish(Printing* q, PrintWant want) {
    q->want = (u8)want;
    plat_wake();
}

/**
 * Free a printing; its page is gone already.
 * @param q (Printing*)
 * @return (void)
 */
static void printing_free(Printing* q) {
    q->page = NULL;
    print_clear(q);
    vec_free(&q->sheets);
    vec_free(&q->wanted);
    buf_free(&q->range);
    buf_free(&q->to);
    buf_free(&q->pdf);
    printers_free(&q->printers);
    free(q);
}

/**
 * Forget the printing in a tab, if there is one, whose page is about to go.
 * @param t (Tab*)
 * @return (void)
 */
void print_forget(Tab* t) {
    Printing* q = t->print;
    if (!q)
        return;
    Page* page = t->page;
    t->page    = q->under;
    t->print   = NULL;
    current    = NULL;
    PG(page_free(page));
    printing_free(q);
}

/**
 * End the printing in a tab, if there is one: its page is there again, and is told.
 * @param t (Tab*) no page may be on the stack but that of a script that waits for the user
 * @return (void)
 */
void print_close(Tab* t) {
    if (!t->print)
        return;
    Page* of = t->print->of;
    if (t->win && win_tab(t->win) == t)
        find_close(t->win);
    print_forget(t);
    PG(page_print_end(of));
    if (t->win)
        take_place(t);
    plat_wake();
}

/**
 * Put the preview over the page of a tab.
 * @param t (Tab*) in a window, with a page
 * @param of (Page*) what to print: that page or a frame in it
 * @param modal (bool) a script waits
 * @return (void)
 */
static void print_open(Tab* t, Page* of, bool modal) {
    if (current) {
        KEEP_APP;
        app_enter(current->of_app);
        print_close(current->t);
    }
    if (!t->win)
        return;
    const PageHost h    = tab_host(t);
    const PageHost mine = {.ud         = t,
                           .cursor     = h.cursor,
                           .invalidate = h.invalidate,
                           .console    = h.console,
                           .scale      = h.scale,
                           .build_page = build};
    Page* p             = NULL;
    Printing* q         = xcalloc(1, sizeof *q);
    *q                  = (Printing){.of_app = app_now,
                                     .t      = t,
                                     .under  = t->page,
                                     .of     = of,
                                     .modal  = modal,
                                     .until  = now_ms() + PATIENCE_MS};
    const time_t now    = time(NULL);
    struct tm tm;
    os_local_time(now, &tm);
    char at[16];
    size_t n = words_time(q->date, sizeof q->date, "%e %B %Y, ", &tm);
    clock_text((f64)now * 1000, at);
    n += (size_t)snprintf(q->date + n, sizeof q->date - n, "%s", at);
    q->set.date = str_trim(str_n(q->date, MIN(n, sizeof q->date - 1)));
    PG(p = page_new(tab_browser(t), &mine, t->pw, t->ph, t->win->dpr));
    if (!p) {
        free(q);
        return;
    }
    if (!modal)
        PG(page_mouse_leave(t->page); page_focus(t->page, false));
    if (!t->win) {
        PG(page_free(p));
        free(q);
        return;
    }
    current = t->print = q;
    t->page            = p;
    PG(page_set_beside(p, true); page_set_dark(p, t->win->dark); page_navigate(p, S("about:print"));
       page_show(p, t->shown));
    for (int i = 0; i < 20 && !q->desk; i++)
        PG(page_step(p, 2));
    bool ok = false;
    if (q->desk)
        PG(ok = page_print_begin(of, &q->set));
    if (t->print != q) {
        if (ok)
            PG(page_print_end(of));
        return;
    }
    q->doc = ok ? page_document(of) : NULL;
    if (!ok || !t->win) {
        print_close(t);
        if (t->win)
            win_toast(t->win, "This page cannot be printed", 0);
        return;
    }
    take_place(t);
    look_for_printers();
    q->came = now_ms();
}

/**
 * Say why the output has failed; the preview stays.
 * @param q (Printing*)
 * @param what (const char*)
 * @return (void)
 */
static void complain(Printing* q, const char* what) {
    PG(node_set_text_content(&q->trouble->n, str_c(what)); page_mark_dirty(q->page));
}

/**
 * Keep the choices from changing while the file is written, or let them change again.
 * @param q (Printing*)
 * @param on (bool)
 * @return (void)
 */
static void set_writing(Printing* q, bool on) {
    q->writing = on;
    q->left    = q->nwanted;
    if (on)
        PG(el_set(q->fields, A_inert, S("")));
    else
        PG(el_remove_attr(q->fields, A_inert));
    PG(print_marks(q));
}

/**
 * Write the file to where it was asked to go and leave the preview, which stays if that fails.
 * @param q (Printing*)
 * @return (bool)
 */
static bool put_file(Printing* q) {
    Tab* t = q->t;
    if (!file_save(q->to.p, buf_str(&q->pdf))) {
        complain(q, "The file could not be saved there.");
        return false;
    }
    Buf say          = {0};
    const char* last = strrchr(q->to.p, '/');
    buf_printf(&say, tr("Saved %s"), last ? last + 1 : q->to.p);
    buf_putc(&say, 0);
    print_close(t);
    if (t->win)
        win_toast(t->win, say.p, 0);
    buf_free(&say);
    return true;
}

/**
 * Send the pages to the printer that was chosen and leave the preview, which stays if that fails.
 * @param q (Printing*)
 * @return (bool)
 */
static bool send_file(Printing* q) {
    Tab* t            = q->t;
    const Printer* to = &q->printers.p[q->place - 1];

    const char* title = app.prof.incognito || !t->title || !*t->title ? "Page" : t->title;
    Buf say = {0}, dir = {0}, path = {0};
    const bool apart = os_temp_dir("print", &dir);
    buf_printf(&path, "%s/page.pdf", apart ? dir.p : "");
    buf_putc(&path, 0);
    bool ok = apart && file_replace(path.p, buf_str(&q->pdf), false);
    ok      = ok && print_ops()->send(&(PrintJob){.printer   = to->id,
                                                  .title     = title,
                                                  .file      = path.p,
                                                  .w         = q->set.w * PT_PX,
                                                  .h         = q->set.h * PT_PX,
                                                  .copies    = q->copies,
                                                  .two_sided = app.prof.set.print.two_sided,
                                                  .landscape = q->set.landscape});
    if (apart) {
        os_remove(path.p);
        os_remove_dir(dir.p);
    }
    buf_free(&dir);
    buf_free(&path);
    if (ok) {
        buf_printf(&say, tr("Sent to %s"), to->name);
        buf_putc(&say, 0);
        print_close(t);
        if (t->win)
            win_toast(t->win, say.p, 0);
    } else
        complain(q, "The printer did not take the pages.");
    buf_free(&say);
    return ok;
}

/**
 * Do a little more of the file, and put it where it goes once it is whole.
 * @param q (Printing*)
 * @return (void)
 */
static void write_on(Printing* q) {
    int left = 0;
    if (!q->pdf.n)
        PG(left = page_print_pdf_step(q->of, q->wanted.p, WRITE_MS, &q->pdf));
    if (left > 0) {
        q->left = left;
        PG(print_marks(q));
        return;
    }
    set_writing(q, false);
    if (left < 0 || !q->pdf.n)
        complain(q, q->place ? "The printer did not take the pages."
                             : "The file could not be saved there.");
    else if (q->place)
        send_file(q);
    else
        put_file(q);
}

/**
 * Stop writing the file; the preview stays.
 * @param q (Printing*)
 * @return (void)
 */
static void stop_writing(Printing* q) {
    PG(page_print_pdf_stop(q->of));
    set_writing(q, false);
}

/**
 * Begin to write the pages that are wanted; print_step goes on with it.
 * @param q (Printing*) with the choices made
 * @return (void)
 */
static void begin_writing(Printing* q) {
    bool whole = false;
    q->pdf.n   = 0;
    if (!q->place && q->nwanted == (int)q->sheets.n)
        PG(whole = page_pdf(q->of, &q->pdf));
    if (!whole)
        q->pdf.n = 0;
    complain(q, "");
    set_writing(q, true);
    plat_wake();
}

/**
 * Write the pages that are wanted into a file; the preview is left when that is done.
 * @param q (Printing*)
 * @param path (const char*)
 * @return (void)
 */
void print_save(Printing* q, const char* path) {
    q->to.n = 0;
    buf_puts(&q->to, str_c(path));
    buf_putc(&q->to, 0);
    q->place = 0;
    begin_writing(q);
}

/**
 * Ask where to save and begin to write the file there.
 * @param q (Printing*)
 * @return (void)
 */
static void save(Printing* q) {
    Tab* t   = q->t;
    Buf name = {0}, path = {0};
    win_page_name(t, ".pdf", &name);
    if (plat_save_panel(t->win, name.p, &path) && t->print == q) {
        buf_putc(&path, 0);
        print_save(q, path.p);
    }
    buf_free(&name);
    buf_free(&path);
}

/**
 * Lay the page out for paper and show the sheets.
 * @param q (Printing*)
 * @return (void)
 */
static void lay_out(Printing* q) {
    int n = 0;
    PG(n = page_print_layout(q->of, &q->set));
    PG(print_clear(q));
    q->stale = false;
    vec_reserve(&q->sheets, (size_t)n + 1);
    q->sheets.n = (size_t)n;
    for (int i = 0; i < n; i++) {
        SheetView* s = &q->sheets.p[i];
        *s           = (SheetView){0};
        page_print_sheet(q->of, i, &s->w, &s->h);
    }
    PG(print_sheets_made(q));
}

/**
 * Do what is due for the preview in a tab.
 * @param t (Tab*) with a printing
 * @param budget (f64) ms
 * @return (f64) when to call again
 */
f64 print_step(Tab* t, f64 budget) {
    Printing* q = t->print;
    if (q->writing && q->want == PRINT_CANCEL && !later.cmd) {
        q->want = PRINT_NOTHING;
        stop_writing(q);
    }
    if (page_document(q->of) != q->doc || q->want == PRINT_CANCEL) {
        print_close(t);
        return 0;
    }
    if (!q->ready) {
        if (!q->modal)
            PG(page_step(q->under, budget));
        if (!t->win || page_document(q->of) != q->doc)
            return 0;
        bool waits = false;
        PG(waits = page_print_loading(q->of));
        if (waits && now_ms() < q->until)
            return MIN(now_ms() + 30, page_next_wake(q->under));
        q->ready = q->stale = true;
    }
    if (q->writing) {
        q->want = PRINT_NOTHING;
        write_on(q);
        if (t->print != q)
            return 0;
        if (q->writing) {
            PG(print_draw(q));
            return now_ms();
        }
    }
    if (q->stale && (now_ms() >= q->relay || q->want))
        lay_out(q);
    if (q->want == PRINT_GO && !q->stale) {
        q->want = PRINT_NOTHING;
        if (q->nwanted && !q->bad) {
            if (q->place)
                begin_writing(q);
            else
                save(q);
        }
        return 0;
    }
    if (!q->stale)
        PG(print_draw(q));
    const f64 again = take_printers(q);
    return q->stale ? MIN(q->relay, again) : again;
}

/**
 * Keep the preview going while a script waits for it, in the place of all else that app_pump does.
 * @param budget (f64)
 * @return (f64) when to call again
 */
f64 print_pump(f64 budget) {
    Printing* q = current;
    if (!q || q->of_app != app_now)
        return INFINITY;
    Tab* t = q->t;
    if (!t->win) {
        print_close(t);
        return 0;
    }
    PG(page_step(t->page, budget));
    const f64 next = print_step(t, budget);
    return t->print ? MIN(next, page_next_wake(t->page)) : 0;
}

/**
 * Tell whether a script still waits for the user to be done with a preview.
 * @return (bool)
 */
bool print_waits(void) { return current && current->modal; }

/**
 * Tell whether a script is on the stack that waits, or has waited, for a preview.
 * @return (bool)
 */
bool print_nested(void) { return nested; }

/**
 * Tell whether a click may go through while a script waits: only the preview takes any.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (bool)
 */
bool print_takes(Win* w, f32 x, f32 y) {
    if (!print_waits() || !current->t->win)
        return true;
    const LayerId l = win_layer(current->t);
    return current->t->win == w && l != L__N && in(chrome_layer_rect(w, l), x, y);
}

/**
 * PageHost.print: show the preview and come back when it is closed.
 * @param ud (void*) Tab
 * @param p (Page*) the page of the tab or a frame in it
 * @return (void)
 */
void print_asked(void* ud, Page* p) {
    Tab* t = ud;
    if (!t->win || t->print || t->muted_dialogs || nested)
        return;
    if (win_layer(t) == L__N)
        win_select(t->win, tabs_find(t->win, t));
    if (win_layer(t) == L__N)
        return;
    KEEP_APP;
    const int was = app.in_page;
    app.in_page   = 0;
    nested        = true;
    print_open(t, p, true);
    if (t->print) {
        plat_nest(print_waits);
        app_enter(kept_app);
        print_close(t);
    }
    nested      = false;
    app.in_page = was;
}

/**
 * Run the command that had to wait for a script, if there is one.
 * @return (void)
 */
void print_later(void) {
    const int cmd = later.cmd;
    if (!cmd)
        return;
    later.cmd = 0;
    if (cmd == CMD_QUIT)
        plat_quit();
    KEEP_APP;
    EACH_APP(a) {
        app_enter(a);
        for (size_t i = 0; i < app.wins.n && cmd != CMD_QUIT; i++)
            if (app.wins.p[i] == later.w) {
                win_command(app.wins.p[i], cmd);
                return;
            }
    }
}

/**
 * End the printing that a script waits for, and have a command run after that.
 * @param w (Win*) or NULL
 * @param cmd (int)
 * @return (bool) false: no script waits
 */
bool print_give_way(Win* w, int cmd) {
    if (!nested)
        return false;
    if (cmd == CMD_CLOSE_TAB || cmd == CMD_CLOSE_WINDOW || cmd == CMD_QUIT) {
        later.w   = w;
        later.cmd = cmd;
        if (current)
            print_wish(current, PRINT_CANCEL);
    }
    return true;
}

/**
 * Carry out a command that is about printing or the reader, or that means something else while one
 * of them is on.
 * @param w (Win*)
 * @param cmd (int)
 * @return (bool) false when it is still to be carried out, by the page, which then is there again
 */
bool print_command(Win* w, int cmd) {
    Tab* t = win_tab(w);
    if (!t || !t->page || app.in_page || (cmd != CMD_PRINT && !t->print))
        return reader_command(w, cmd);
    switch (cmd) {
    case CMD_PRINT:
        if (!t->print)
            print_open(t, t->page, false);
        return true;
    case CMD_ZOOM_IN:
    case CMD_ZOOM_OUT:
    case CMD_ZOOM_RESET:
        return true;
    case CMD_BACK:
    case CMD_FORWARD:
    case CMD_RELOAD:
    case CMD_RELOAD_HARD:
    case CMD_STOP:
    case CMD_FIND:
    case CMD_FIND_NEXT:
    case CMD_FIND_PREV:
    case CMD_FIND_SELECTION:
    case CMD_READER:
    case CMD_STYLE_SITE:
    case CMD_HIDE_ELEMENT:
        print_close(t);
        return !t->win || reader_command(w, cmd);
    default:
        return reader_command(w, cmd);
    }
}
