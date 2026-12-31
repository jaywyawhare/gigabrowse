#include "drive.h"
#include "os.h"
#include "passkey_ask.h"
#include "shelf.h"
#include "vault.h"
#include "mirror.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
static VEC(char*) lines;
static size_t at;
static f64 until, idle_since, deadline;
static Mods mods;
static int paced;
static _Atomic f64 ends_at;

static struct {
    pthread_mutex_t mu;
    Buf in;
    bool live, more;
} feed = {.mu = PTHREAD_MUTEX_INITIALIZER};

static struct {
    bool on;
    int left, total;
    f32 x, y, dy, w0, h0, w1, h1;
    bool sweep;
} anim;

FrameLog frame_log;
const char* drive_file;

/**
 * Return the value at fraction p of n sorted values, or 0 when there are none.
 * @param v (f64*)
 * @param n (int)
 * @param p (f64)
 * @return (f64)
 */
static f64 pct(f64* v, int n, f64 p) { return n ? v[CLAMP((int)(p * n), 0, n - 1)] : 0; }

/**
 * Order two f64 for qsort.
 * @param a (const void*)
 * @param b (const void*)
 * @return (int)
 */
static int cmp(const void* a, const void* b) {
    f64 x = *(const f64*)a, y = *(const f64*)b;
    return x < y ? -1 : x > y;
}

/**
 * Write a PNG of the window put together from our own layers.
 * @param w (Win*)
 * @param file (const char*)
 * @return (void)
 */
void drive_compose(Win* w, const char* file) {
    Surface* s = surface_new((int)lroundf(w->w * w->dpr), (int)lroundf(w->h * w->dpr));
    Buf b      = {0};
    if (!s || !plat_compose(w, s) || !png_encode(s, &b) || !file_write(file, buf_str(&b)))
        printf("shot: could not write %s\n", file);
    if (s)
        surface_free(s);
    buf_free(&b);
}

static char* stuck_shot;
static int stuck_say;

/**
 * Answer the notice that a page is not responding, once, and draw the window with it.
 * @param w (Win*) or NULL: only tell whether the script has an answer
 * @return (int) STUCK_
 */
int drive_stuck(Win* w) {
    if (!w || !stuck_shot)
        return stuck_shot ? stuck_say : STUCK_USUAL;
    drive_compose(w, stuck_shot);
    free(stuck_shot);
    stuck_shot = NULL;
    return stuck_say;
}

/**
 * Print intervals and paint times of the logged frames.
 * @return (void)
 */
static void report_frames(void) {
    int n = frame_log.n;
    if (n < 2) {
        printf("frames: %d\n", n);
        return;
    }
    f64 *gap = xmalloc(sizeof(f64) * (size_t)n), *work = xmalloc(sizeof(f64) * (size_t)n),
        *page = xmalloc(sizeof(f64) * (size_t)n);
    int late  = 0;
    for (int i = 0; i < n; i++) {
        work[i] = frame_log.p[i].work;
        page[i] = frame_log.p[i].page;
        if (i)
            gap[i - 1] = frame_log.p[i].t - frame_log.p[i - 1].t;
    }
    qsort(gap, (size_t)n - 1, sizeof *gap, cmp);
    qsort(work, (size_t)n, sizeof *work, cmp);
    qsort(page, (size_t)n, sizeof *page, cmp);
    f64 med = pct(gap, n - 1, .5);
    for (int i = 0; i < n - 1; i++)
        late += gap[i] > med * 1.5;
    printf("%s: %d  interval ms p50 %.2f p95 %.2f p99 %.2f max %.2f  late %d  work ms p50 %.2f p95 "
           "%.2f p99 %.2f max %.2f  page paint p50 %.2f p95 %.2f\n",
           drv_unseen()               ? "frames (window not visible, timer driven)"
           : frame_log.linked < n / 2 ? "frames (display link silent, timer driven)"
                                      : "frames",
           n, med, pct(gap, n - 1, .95), pct(gap, n - 1, .99), gap[n - 2], late, pct(work, n, .5),
           pct(work, n, .95), pct(work, n, .99), work[n - 1], pct(page, n, .5), pct(page, n, .95));
    free(gap);
    free(work);
    free(page);
}

/**
 * Print windows, tabs and downloads.
 * @param w (Win*)
 * @return (void)
 */
static void report_state(Win* w) {
    if (app.prof.incognito)
        printf("private\n");
    drive_ask_state();
    for (size_t i = 0; i < app.wins.n; i++) {
        Win* x = app.wins.p[i];
        printf("window %zu%s %.0fx%.0f @%.1f focus=%d omni=%d/%d find=%d(%d/%d) dl=%d cursor=%d "
               "hover=%d status=\"%s\"\n",
               i, x == w ? "*" : "", x->w, x->h, x->dpr, x->focus, x->omni.open, x->omni.n,
               x->find_open, x->find_i, x->find_n, x->dl_open, x->cursor, x->hover.kind,
               win_tab(x)->status);
        for (size_t k = 0; k < x->tabs.n; k++) {
            Tab* t = x->tabs.p[k];
            printf("  tab %zu%s url=%s title=\"%s\" security=%d icon=%d loading=%d asleep=%d "
                   "zoom=%.2f addr=\"" STR_FMT "\"\n",
                   k, (int)k == x->active ? "*" : "", t->url, t->title, t->security,
                   t->icon != NULL, t->loading, t->memo != NULL, t->page ? page_zoom(t->page) : 0,
                   STR_ARG(buf_str(&t->addr.text)));
            const BlockedHost* last;
            int nlast;
            printf("    pinned=%d space=%d folder=\"%s\" mate=%d loaded=%d process=%lld refused=%d",
                   t->pinned, t->space, t->folder ? t->folder->name : "",
                   t->split ? tabs_find(x, split_tab(t, !split_pane(t))) : -1, t->page != NULL,
                   (long long)(t->page ? page_process(t->page) : 0), block_count(t, &last, &nlast));
            for (int h = 0; h < nlast; h++)
                printf(" %s*%d", last[h].host, last[h].n);
            if (permit_in_use(t))
                printf(" recording=%u", permit_in_use(t));
            i64 of[64];
            const int frames = t->page ? page_frame_processes(t->page, of, ARRAY_LEN(of)) : 0;
            for (int f = 0; f < MIN(frames, (int)ARRAY_LEN(of)); f++)
                printf("%s%lld", f ? "," : " frames=", (long long)of[f]);
            printf("\n");
        }
    }
    const Rect small = pip_size();
    printf("  pip %.0fx%.0f playing=", small.w, small.h);
    for (size_t k = 0; k < w->tabs.n; k++)
        printf("%d", w->tabs.p[k]->playing);
    NowPlaying now;
    if (playing_now(&now))
        printf(" now=\"" STR_FMT "\" by \"" STR_FMT "\" %s %.0f/%.0f", STR_ARG(now.title),
               STR_ARG(now.artist), now.playing ? "plays" : "paused", now.time, now.duration);
    printf("\n");
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        printf("  download %s state=%d got=%lld err=%s\n", d->path, d->state, (long long)d->got,
               d->err ? d->err : "");
    }
}

/**
 * Write a picture of the small window for video, as large as it is, to a file.
 * @param file (const char*)
 * @return (void)
 */
static void pip_shot(const char* file) {
    const Rect r = pip_size();
    Surface* s   = r.w > 0 ? surface_new((int)r.w * 2, (int)r.h * 2) : NULL;
    Buf b        = {0};
    if (!s || !pip_picture(s, 2) || !png_encode(s, &b) || !file_write(file, buf_str(&b)))
        printf("pipshot: no picture\n");
    surface_free(s);
    buf_free(&b);
}

typedef struct {
    char name[24];
    char* arg;
    f32 v[5];
    int n;
} Step;

static f32 at_x, at_y;

/**
 * Tell whether a step is the named command.
 * @param s (const Step*)
 * @param name (const char*)
 * @return (bool)
 */
static bool is(const Step* s, const char* name) { return !strcmp(s->name, name); }

/**
 * Find the names cmd, shift, alt and ctrl in a text.
 * @param names (const char*)
 * @return (Mods)
 */
static Mods mods_of(const char* names) {
    return (Mods){.meta  = strstr(names, "cmd"),
                  .shift = strstr(names, "shift"),
                  .alt   = strstr(names, "alt"),
                  .ctrl  = strstr(names, "ctrl")};
}

/**
 * Print how long the start took, and how long a command takes until its frame is painted.
 * @param s (const Step*)
 * @param w (Win*)
 * @return (bool) false when the step asks for neither
 */
static bool run_clock(const Step* s, Win* w) {
    if (is(s, "launch")) {
        f64 t = now_ms() - (wall_ms() - os_started());
        printf("launch: windows %.1f ms, first frame %.1f ms, first page %.1f ms\n",
               frame_log.launched - t, frame_log.first - t, frame_log.loaded - t);
        return true;
    }
    if (!is(s, "time") || !w)
        return false;
    f64 t0 = now_ms();
    if (s->n)
        win_command(w, (int)s->v[0]);
    else
        win_insert_text(w, str_c(s->arg));
    f64 t1 = now_ms();
    plat_tick();
    printf("time: %s took %.2f ms and its frame %.2f ms\n", s->arg, t1 - t0, now_ms() - t1);
    return true;
}

/**
 * Remember what to answer: "FILE wait" or "FILE stop".
 * @param s (const Step*)
 * @return (bool) false when it is another command
 */
static bool run_stuck(const Step* s) {
    if (!is(s, "stuck"))
        return false;
    const char* end = strrchr(s->arg, ' ');
    free(stuck_shot);
    stuck_shot = end ? str_dupz(str_n(s->arg, (size_t)(end - s->arg))) : NULL;
    stuck_say  = end && !strcmp(end, " wait") ? STUCK_WAIT : STUCK_STOP;
    return true;
}

/**
 * Run a step that reports on the process; false when it is none.
 * @param s (const Step*)
 * @param w (Win*) front window or NULL
 * @return (bool)
 */
static bool run_report(const Step* s, Win* w) {
    if (is(s, "echo"))
        printf("%s\n", s->arg);
    else if (is(s, "said"))
        printf("said: %s\n", app.said ? app.said : "");
    else if (is(s, "clip")) {
        Buf b = {0};
        plat_clip_read(&b);
        printf("clip: " STR_FMT "\n", STR_ARG(buf_str(&b)));
        buf_free(&b);
    } else if (is(s, "windows"))
        for (size_t i = 0; i < app.wins.n; i++)
            printf("windowid %ld\n", drv_window_id(app.wins.p[i]));
    else if (is(s, "mem")) {
        static f64 cpu0, at0;
        f64 cpu = os_cpu_time(), now = now_ms();
        printf("mem: %.1f MB, js heap %.1f MB, %zu tabs, processor %.1f %% since the last time\n",
               (f64)os_mem_used() / 1048576, (f64)jars_heap() / 1048576, w ? w->tabs.n : 0,
               (cpu - cpu0) / (now - at0) * 100);
        cpu0 = cpu;
        at0  = now;
    } else if (is(s, "frames")) {
        report_frames();
        printf("pumps: %d\n", frame_log.pumps);
        frame_log.n = frame_log.pumps = frame_log.linked = 0;
    } else
        return false;
    return true;
}

/**
 * Do what the key of the quick window does and print the time until the first frame of what is in
 * front then.
 * @return (void)
 */
static void summon(void) {
    f64 cpu = (f64)clock(), t = now_ms();
    quick_summon();
    f64 made = (f64)clock();
    plat_tick();
    printf("summon: processor %.2f ms, of it %.2f ms for the frame; %.2f ms by the clock\n",
           ((f64)clock() - cpu) / (CLOCKS_PER_SEC / 1000),
           ((f64)clock() - made) / (CLOCKS_PER_SEC / 1000), now_ms() - t);
}

/**
 * Run a step that needs no window; false when it is none.
 * @param s (const Step*)
 * @param w (Win*) front window or NULL
 * @return (bool)
 */
static bool run_app(const Step* s, Win* w) {
    if (is(s, "menubar"))
        drv_menubar(w, s->arg);
    else if (is(s, "wait"))
        until = now_ms() + s->v[0];
    else if (is(s, "idle")) {
        idle_since = 0;
        deadline   = now_ms() + (s->n > 0 ? s->v[0] : 10000);
    } else if (is(s, "activate"))
        drv_activate();
    else if (is(s, "dark"))
        plat_apply_theme(s->v[0] > 0 ? THEME_DARK : THEME_LIGHT);
    else if (is(s, "cmd"))
        drv_command((int)s->v[0]);
    else if (is(s, "hold"))
        mods = mods_of(s->arg);
    else if (is(s, "link")) {
        ptrdiff_t sp = str_find_ch(str_c(s->arg), ' ');
        Str url      = sp < 0 ? str_c(s->arg) : str_n(s->arg, (size_t)sp);
        link_arrived(url, sp < 0 ? S("") : str_c(s->arg + sp + 1));
    } else if (is(s, "summon"))
        summon();
    else if (is(s, "pressure"))
        sleep_pressure((int)s->v[0]);
    else if (is(s, "clock")) {
        f64 ms = s->v[0] * 36e5;
        time_shift(ms, s->v[1] ? 0 : ms);
        shelf_look();
    } else if (is(s, "age")) {
        for (size_t i = 0; i < app.wins.n; i++)
            for (size_t k = 0; k < app.wins.p[i]->tabs.n; k++)
                app.wins.p[i]->tabs.p[k]->seen -= s->v[0] * 6e4;
        app.sleep_due = 0;
        plat_wake();
    } else if (is(s, "rest") && feed.live) {
        pthread_mutex_lock(&feed.mu);
        if (at == lines.n && !feed.more) {
            paced = (int)CLAMP(s->v[0], 0, 240);
            drv_rest(true);
        }
        pthread_mutex_unlock(&feed.mu);
    } else
        return false;
    return true;
}

/**
 * Run a step that moves or presses the mouse; false when it is none.
 * @param s (const Step*)
 * @param w (Win*)
 * @return (bool)
 */
static bool run_mouse(const Step* s, Win* w) {
    f32 x = s->v[0], y = s->v[1];
    bool right = s->v[2] == 2;
    if (is(s, "move"))
        drv_mouse(w, w->buttons || w->drag.on || w->selecting ? DRV_DRAG : DRV_MOVE, x, y, 0, mods);
    else if (is(s, "down"))
        drv_mouse(w, right ? DRV_RIGHT_DOWN : DRV_DOWN, x, y, 1, mods);
    else if (is(s, "up"))
        drv_mouse(w, right ? DRV_RIGHT_UP : DRV_UP, x, y, 1, mods);
    else if (is(s, "click")) {
        drv_mouse(w, DRV_MOVE, x, y, 0, mods);
        for (int k = 1; k <= MAX(1, (int)s->v[3]); k++) {
            drv_mouse(w, right ? DRV_RIGHT_DOWN : DRV_DOWN, x, y, k, mods);
            drv_mouse(w, right ? DRV_RIGHT_UP : DRV_UP, x, y, k, mods);
        }
    } else if (is(s, "wheel")) {
        win_wheel(w, x, y, s->v[2], s->v[3], (Mods){0});
        plat_wake();
    } else if (is(s, "fingers")) {
        win_fingers(w, x, y, s->v[2], s->v[3], (Mods){0},
                    (WheelPhase)CLAMP((int)s->v[4], WHEEL_LOOSE, WHEEL_COAST));
        plat_wake();
    } else
        return false;
    return true;
}

/**
 * Start a scroll or a change of the window size that goes on for some frames; false if none.
 * @param s (const Step*)
 * @param w (Win*)
 * @return (bool)
 */
static bool run_animation(const Step* s, Win* w) {
    bool glide = is(s, "glide"), size = is(s, "size");
    if (!glide && !size && !is(s, "sweep"))
        return false;
    frame_log.n = frame_log.linked = 0;
    anim.on                        = true;
    anim.sweep                     = !glide;
    if (glide) {
        anim.x    = s->v[0];
        anim.y    = s->v[1];
        anim.dy   = s->v[2];
        anim.left = anim.total = (int)s->v[3];
        return true;
    }
    anim.w0   = w->w;
    anim.h0   = w->h;
    anim.w1   = s->v[0];
    anim.h1   = s->v[1];
    anim.left = anim.total = size ? 1 : (int)s->v[2];
    return true;
}

/**
 * Press the key that the argument "code text modifiers" describes.
 * @param w (Win*)
 * @param arg (const char*)
 * @return (void)
 */
static void press_key(Win* w, const char* arg) {
    static const char* const names[][2] = {{"-", ""},
                                           {"cr", "\r"},
                                           {"esc", "\033"},
                                           {"tab", "\t"},
                                           {"backtab", "\031"},
                                           {"del", "\177"},
                                           {"space", " "},
                                           {"up", "\xEF\x9C\x80"},
                                           {"down", "\xEF\x9C\x81"},
                                           {"left", "\xEF\x9C\x82"},
                                           {"right", "\xEF\x9C\x83"},
                                           {"home", "\xEF\x9C\xA9"},
                                           {"end", "\xEF\x9C\xAB"}};
    char text[16] = "", held[40] = "";
    int code = 0;
    sscanf(arg, "%d %15s %39s", &code, text, held);
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        if (!strcmp(text, names[i][0])) {
            strcpy(text, names[i][1]);
            break;
        }
    Mods m = mods_of(held);
    if (!strcmp(text, "\031"))
        m.shift = true;
    drv_key(w, code, text, m, false);
}

/**
 * Run a step that types or edits; false when it is none.
 * @param s (const Step*)
 * @param w (Win*)
 * @return (bool)
 */
static bool run_keys(const Step* s, Win* w) {
    if (is(s, "key"))
        press_key(w, s->arg);
    else if (is(s, "mod"))
        drv_key(w, 59, "", mods_of(s->arg), true);
    else if (is(s, "type"))
        for (const char *c = s->arg, *end = c + strlen(c); c < end;) {
            char one[5] = "";
            utf8_put(one, utf8_next(&c, end));
            drv_key(w, 0, one, (Mods){0}, false);
        }
    else if (is(s, "compose")) {
        Str text = str_c(s->arg);
        win_mark_text(w, text, (u32)text.n, (u32)text.n);
        plat_wake();
    } else if (is(s, "commit")) {
        win_insert_text(w, str_c(s->arg));
        plat_wake();
    } else if (is(s, "edit")) {
        win_edit(w, s->arg);
        plat_wake();
    } else
        return false;
    return true;
}

/**
 * Drop a file on the window or drag it over the window; false for other steps.
 * @param s (const Step*)
 * @param w (Win*)
 * @return (bool)
 */
static bool run_drop(const Step* s, Win* w) {
    bool drop = is(s, "drop");
    if (!drop && !is(s, "dropover"))
        return false;
    char path[1024] = "";
    sscanf(s->arg, "%*f %*f %1023[^\n]", path);
    Str p = str_c(path);
    if (drop)
        win_drop(w, s->v[0], s->v[1], &p, 1, S(""));
    else
        printf("dropover: %d\n", win_drag_over(w, s->v[0], s->v[1], &p, 1, S(""), false));
    plat_wake();
    return true;
}

/**
 * Keep the middle of the first element that matches a selector for the "@" of later steps.
 * @param w (Win*)
 * @param selector (const char*)
 * @param print (bool) print where it is instead, in window points
 * @return (void)
 */
static void find_place(Win* w, const char* selector, bool print) {
    Page* p = win_tab(w)->page;
    Rect r;
    page_spot(p, str_c(selector), &r);
    if (print) {
        printf("place: %.2f %.2f %.2f %.2f\n", r.x + mirror_rect(w, w->g.page).x, r.y + w->g.page.y,
               r.w, r.h);
        return;
    }
    if (r.w <= 0) {
        printf("at: nothing shown for %s\n", selector);
        return;
    }
    at_x = r.x + r.w / 2 + mirror_rect(w, w->g.page).x;
    at_y = r.y + r.h / 2 + w->g.page.y;
}

/**
 * Turn one of the accessibility settings of the system on or off, for this run only.
 * @param s (const Step*) "motion", "contrast", "color", "keys" or "voiceover", and 0 or 1
 * @param w (Win*)
 * @return (void)
 */
static void set_access(const Step* s, Win* w) {
    static const struct {
        const char* name;
        size_t at;
    } sets[] = {{"motion", offsetof(App, reduce_motion)},
                {"contrast", offsetof(App, more_contrast)},
                {"color", offsetof(App, no_color_only)},
                {"keys", offsetof(App, all_keys)},
                {"voiceover", offsetof(App, voiceover)}};

    char name[20] = "";
    int on        = 0;
    sscanf(s->arg, "%19s %d", name, &on);
    for (size_t i = 0; i < ARRAY_LEN(sets); i++)
        if (!strcmp(sets[i].name, name))
            EACH_APP(a) * (bool*)((char*)a + sets[i].at) = on;
    EACH_APP(a) jars_comfort(a);
    plat_backdrop(w);
    win_dirty(w, DIRTY_UI);
}

/**
 * Plug a security key made of software in, or pull it out.
 * @param arg (const char*) its kind and a PIN
 * @return (void)
 */
static void plug(const char* arg) {
    static const char* const kinds[] = {"u2f", "ctap2", "ctap21"};
    char kind[8] = "", pin[64] = "";
    sscanf(arg, "%7s %63s", kind, pin);
    soft_free(soft_plugged[0]);
    soft_plugged[0] = NULL;
    for (size_t i = 0; i < ARRAY_LEN(kinds); i++)
        if (!strcmp(kind, kinds[i])) {
            SoftKey* k = soft_plugged[0] = soft_new((SoftKind)i);
            k->store = k->prf = true;
            k->touched        = false;
            snprintf(k->pin, sizeof k->pin, "%s", pin);
        }
}

/**
 * Run a step that the window layer does: pictures, dialogs, menus, assistive technology,
 * which window the next steps are for.
 * @param s (const Step*)
 * @param w (Win*)
 * @return (bool) false when it is none
 */
static bool run_layer(const Step* s, Win* w) {
    if (str_starts(str_c(s->name), S("ax")))
        drv_ax(w, s->name, s->arg);
    else if (is(s, "shot") || is(s, "shotmenu") || is(s, "shotsheet")) {
        if (is(s, "shot") && win_tab(w))
            page_settle(win_tab(w)->page);
        drv_shot(w, s->name, s->arg);
    } else if (is(s, "button") || is(s, "field"))
        drv_dialog(w, s->name, s->arg);
    else if (is(s, "pick") || is(s, "unmenu"))
        drv_menu(is(s, "pick") ? s->arg : NULL);
    else if (is(s, "strip"))
        strip_begin(w, s->arg);
    else if (is(s, "front"))
        app.front = app.wins.p[CLAMP((int)s->v[0], 0, (int)app.wins.n - 1)];
    else
        return false;
    return true;
}

/**
 * Run a step that asks or changes the page or the state of the window; false when it is none.
 * @param s (const Step*)
 * @param w (Win*)
 * @return (bool)
 */
static bool run_page(const Step* s, Win* w) {
    if (is(s, "keywin"))
        win_set_key(w, s->v[0] > 0);
    else if (is(s, "nav"))
        win_navigate(w, str_c(s->arg));
    else if (is(s, "open"))
        win_open(w, str_c(s->arg), true, -1);
    else if (is(s, "js")) {
        Buf b = {0};
        page_eval(win_tab(w)->page, str_c(s->arg), &b);
        printf("js: " STR_FMT "\n", STR_ARG(buf_str(&b)));
        buf_free(&b);
        plat_wake();
    } else if (is(s, "at") || is(s, "place"))
        find_place(w, s->arg, is(s, "place"));
    else if (is(s, "state"))
        report_state(w);
    else if (is(s, "network"))
        printf("network process=%lld\n",
               (long long)net_process_number(browser_net(page_browser(win_tab(w)->page))));
    else if (is(s, "pipshot"))
        pip_shot(s->arg);
    else if (is(s, "pip"))
        pip_press((PipPart)CLAMP((int)s->v[0], 0, PIP__N - 1));
    else if (is(s, "pipmouse"))
        pip_mouse((PipMouse)CLAMP((int)s->v[0], 0, PIP_UP), s->v[1], s->v[2]);
    else if (is(s, "access"))
        set_access(s, w);
    else if (is(s, "owner"))
        secret_stand_in.owner = s->v[0] > 0;
    else if (is(s, "locale"))
        snprintf(picker_habits.locale, sizeof picker_habits.locale, "%s", s->arg);
    else if (is(s, "language"))
        language_choose(s->arg);
    else if (is(s, "pad"))
        pads_script((int)s->v[0], s->v[1] >= 0, (u32)MAX(s->v[1], 0), s->v[2], s->v[3]);
    else if (is(s, "softkey"))
        plug(s->arg);
    else if (is(s, "touch") && soft_plugged[0]) {
        pthread_mutex_lock(&soft_plugged[0]->lock);
        soft_plugged[0]->touched = s->v[0] > 0;
        pthread_mutex_unlock(&soft_plugged[0]->lock);
    } else
        return run_layer(s, w);
    return true;
}

/**
 * Run one line of the script; an argument that starts with "@" means the place found by "at".
 * @param line (char*)
 * @return (void)
 */
static void run(char* line) {
    app_enter(app_ahead());
    Win* w   = app_front();
    Step s   = {0};
    int used = 0;
    if (sscanf(line, "%23s %n", s.name, &used) < 1 || is(&s, "#"))
        return;
    s.arg = line + (used ? used : (int)strlen(line));
    if (is(&s, "type") || is(&s, "compose") || is(&s, "commit"))
        s.arg = line + MIN(strcspn(line, " ") + 1, strlen(line));
    s.n = sscanf(s.arg, "%f %f %f %f %f", &s.v[0], &s.v[1], &s.v[2], &s.v[3], &s.v[4]);
    if (*s.arg == '@') {
        size_t k = strlen(s.arg) + 64;
        char* q  = xmalloc(k);
        snprintf(q, k, "%s %.1f %.1f%s", s.name, at_x, at_y, s.arg + 1);
        run(q);
        free(q);
        return;
    }
    if (is(&s, "quit")) {
        fflush(stdout);
        plat_quit();
        return;
    }
    if ((drive_asks() && drive_answer(s.name, s.arg)) || run_report(&s, w) || run_clock(&s, w) ||
        run_app(&s, w) || run_stuck(&s))
        return;
    if (!w) {
        printf("%s: no window\n", s.name);
        return;
    }
    if (!run_page(&s, w) && !run_mouse(&s, w) && !run_animation(&s, w) && !run_keys(&s, w) &&
        !run_drop(&s, w))
        printf("unknown command %s\n", s.name);
}

/**
 * Advance a scripted scroll or resize; call once per display refresh, before painting.
 * @return (void)
 */
void drive_frame(void) {
    if (!anim.on)
        return;
    app_enter(app_ahead());
    Win* w = app_front();
    if (!w) {
        anim.on = false;
        return;
    }
    if (anim.sweep) {
        f32 k = 1 - (f32)(anim.left - 1) / (f32)anim.total;
        anim.left--;
        drv_resize(w, anim.w0 + (anim.w1 - anim.w0) * k, anim.h0 + (anim.h1 - anim.h0) * k);
    } else {
        anim.left--;
        win_wheel(w, anim.x, anim.y, 0, anim.dy, (Mods){0});
    }
    if (anim.left <= 0) {
        anim.on = false;
        until   = now_ms() + 60;
    }
}

/**
 * Tell whether a scripted scroll or resize is going on.
 * @return (bool)
 */
bool drive_wants_frame(void) { return anim.on; }

/**
 * Tell how many frames a second a window that nobody can see gets while the script rests.
 * @return (int) 0: none
 */
int drive_frames(void) { return paced; }

/**
 * Return after how many seconds a run ends that is stuck, so that none stays on the user's screen:
 * 60, or what DRIVE_SECONDS in the environment says.
 * @return (int)
 */
static int script_limit(void) {
    const char* limit = getenv("DRIVE_SECONDS");
    return limit ? CLAMP(atoi(limit), 1, 600) : 60;
}

/**
 * Queue the complete lines at the start of a text; returns how many bytes they take.
 * @param text (Str)
 * @return (size_t)
 */
static size_t queue_lines(Str text) {
    size_t start = 0;
    for (size_t i = 0; i < text.n; i++) {
        if (text.p[i] != '\n')
            continue;
        if (i > start)
            vec_push(&lines, str_dupz(str_sub(text, start, i)));
        start = i + 1;
    }
    return start;
}

/**
 * Thread: hand on what comes in on stdin.
 * @param arg (void*)
 * @return (void*)
 */
static void* read_input(void* arg) {
    char chunk[4096];
    ptrdiff_t n;
    do {
        n = os_read(0, chunk, sizeof chunk);
        pthread_mutex_lock(&feed.mu);
        buf_puts(&feed.in, n > 0 ? str_n(chunk, (size_t)n) : S("\nquit\n"));
        feed.more = true;
        pthread_mutex_unlock(&feed.mu);
        drv_rest(false);
    } while (n > 0);
    return arg;
}

/**
 * Queue the lines that have come in on stdin since the last call.
 * @return (void)
 */
static void take_input(void) {
    pthread_mutex_lock(&feed.mu);
    bool more = feed.more;
    if (more) {
        size_t used = queue_lines(buf_str(&feed.in));
        feed.in.n -= used;
        memmove(feed.in.p, feed.in.p + used, feed.in.n);
        feed.more = false;
    }
    pthread_mutex_unlock(&feed.mu);
    if (more)
        drv_limit(script_limit());
}

/**
 * Say which tabs still load and what they wait for.
 * @return (void)
 */
static void print_waiting(void) {
    Buf b = {0};
    buf_puts(&b, S("idle: still loading\n"));
    EACH_TAB(t) {
        if (t->loading && t->page)
            page_pending(t->page, &b);
    }
    printf(STR_FMT, STR_ARG(buf_str(&b)));
    buf_free(&b);
}

/**
 * Run the next line of the script once what it waits for is over.
 * @return (void)
 */
static void step(void) {
    f64 now = now_ms();
    paced   = 0;
    static f64 last;
    if (now - last > 6 && drv_unseen()) {
        last = now;
        plat_tick();
    }
    strip_step(app_front());
    if (drv_busy() || drive_ask_closing())
        return;
    if (anim.on) {
        plat_wake();
        if (now < until + 30000)
            return;
        anim.on = false;
    }
    if (feed.live)
        take_input();
    if (now < until)
        return;
    if (deadline > 0) {
        bool busy = false;
        EACH_APP(a) {
            for (size_t i = 0; i < a->wins.n; i++)
                for (size_t k = 0; k < a->wins.p[i]->tabs.n; k++)
                    busy |= a->wins.p[i]->tabs.p[k]->loading;
        }
        if (busy)
            idle_since = 0;
        else if (!idle_since)
            idle_since = now;
        if (now < deadline && (busy || now - idle_since < 120))
            return;
        if (busy)
            print_waiting();
        deadline = 0;
    }
    if (at < lines.n) {
        until = now;
        run(lines.p[at++]);
        fflush(stdout);
    }
}

/**
 * Run the next line of the script if it is due: for a loop that waits inside one of its lines.
 * @return (void)
 */
void drive_step(void) { step(); }

/**
 * Tell whether lines have come in on stdin that nobody has read, as when a page keeps the browser
 * busy.
 * @return (bool)
 */
bool drive_waits(void) {
    pthread_mutex_lock(&feed.mu);
    bool more = feed.more;
    pthread_mutex_unlock(&feed.mu);
    return more;
}

/**
 * Load the script in file, "-" for stdin, and start running it.
 * @param file (const char*)
 * @return (void)
 */
void drive_start(const char* file) {
    services_pretend();
    if (!strcmp(file, DRIVE_NOBODY))
        return;
    bool live = !strcmp(file, "-");
    Buf b     = {0};
    feed.live = live;
    until     = live ? 0 : now_ms() + 50;
    if (!live && !file_read(file, &b)) {
        fprintf(stderr, "browser: cannot read %s\n", file);
        return;
    }
    buf_putc(&b, '\n');
    queue_lines(buf_str(&b));
    buf_free(&b);
    frame_log.on = true;
    drv_start(step, script_limit());
    if (live)
        os_thread(read_input, NULL, 0);
}

/**
 * End a run that has not ended by itself.
 * @param arg (void*)
 * @return (void*)
 */
static void* watchdog(void* arg) {
    for (f64 left; (left = atomic_load(&ends_at) - now_ms()) > 0;)
        os_sleep(left);
    fprintf(stderr, "browser: the script took too long\n");
    _Exit(124);
}

/**
 * Have the process end after some time, counted anew with every call.
 * @param seconds (int)
 * @return (void)
 */
void drive_end_after(int seconds) {
    if (atomic_exchange(&ends_at, now_ms() + 1000. * seconds) == 0)
        os_thread(watchdog, NULL, 0);
}
