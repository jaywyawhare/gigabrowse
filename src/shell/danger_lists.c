#include "danger.h"
#include "os.h"
#include "release.h"
#include "window_priv.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>

#define TEXT_MAX (64u << 20)
#define HOUR 3600e3
#define DAY (24 * HOUR)
#define LOOK_AGAIN 300.
#define FIRST_WAIT 20e3
#define STALE (30 * DAY)

static const struct {
    DangerSource shown;
    const char *file, *url;
    DangerKind kind;
    f64 every;
    size_t least;
} sources[DANGER_LISTS] = {
    {{"Phishing, malware and fraud, seen lately",
      "HaGeZi\xE2\x80\x99s Threat Intelligence Feeds, GPL 3", "cdn.jsdelivr.net"},
     "threats",
     "https://cdn.jsdelivr.net/gh/hagezi/dns-blocklists@latest/wildcard/tif.medium-onlydomains.txt",
     DANGER_MIXED,
     DAY,
     30000},
    {{"Phishing, all known sites", "Phishing.Database, MIT license", "phish.co.za"},
     "phishing",
     "https://phish.co.za/latest/phishing-domains-ACTIVE.txt",
     DANGER_PHISHING,
     7 * DAY,
     50000},
};

static struct {
    f64 due[DANGER_LISTS];
    bool known;
    f64 start;
    bool wanted[DANGER_LISTS];
    int at;
    NetRequest* req;
    Buf text;
    int status;
    bool pending, too_long;
    pthread_t worker;
    bool working;
    atomic_bool stop, ready;
    DangerTable* table;
    size_t bad;
    f64 when;
    const char* refused;
    u64 serial[DANGER_LISTS];
    u64 came;
    char* error;
    int error_of;
} g_up;

/**
 * Write the path of the file of a list.
 * @param out (char[PATH_MAX])
 * @param list (int) or -1 for the folder
 * @return (bool) false when the profile is not on disk
 */
static bool path_of(char out[PATH_MAX], int list) {
    return app.prof.dir &&
           snprintf(out, PATH_MAX, "%s/danger%s%s", app.prof.dir, list < 0 ? "" : "/",
                    list < 0 ? "" : sources[list].file) < PATH_MAX;
}

/**
 * Tell whether this build takes lists that are signed, and no others. One that lacks the key to
 * check them takes none.
 * @return (bool)
 */
static bool has_signed(void) { return release_info.lists_url[0] != 0; }

/**
 * Tell where a list comes from.
 * @param list (int) below DANGER_LISTS
 * @return (const DangerSource*)
 */
const DangerSource* danger_source(int list) {
    static DangerSource now[DANGER_LISTS];
    static char hosts[DANGER_LISTS][200];
    now[list] = sources[list].shown;
    if (has_signed()) {
        Str host = url_host_of(str_c(release_info.lists_url));
        snprintf(hosts[list], sizeof hosts[list], STR_FMT, STR_ARG(host));
        now[list].host = hosts[list];
    }
    return &now[list];
}

/**
 * Return the number of the signed list that is here.
 * @param list (int)
 * @return (u64) 0 for none
 */
static u64 serial_of(int list) {
    char path[PATH_MAX + 8];
    Buf b = {0};
    if (!g_up.serial[list] && path_of(path, list)) {
        strcat(path, ".serial");
        if (file_read(path, &b))
            g_up.serial[list] = (u64)MAX(whole_number(str_trim(buf_str(&b))), 0);
        buf_free(&b);
    }
    return g_up.serial[list];
}

/**
 * Keep the number of a signed list that was taken.
 * @param list (int)
 * @param serial (u64)
 * @return (void)
 */
static void serial_set(int list, u64 serial) {
    char path[PATH_MAX + 8], text[32];
    g_up.serial[list] = serial;
    snprintf(text, sizeof text, "%llu\n", (unsigned long long)serial);
    if (path_of(path, list) && !file_replace(strcat(path, ".serial"), str_c(text), false))
        LOGW("shell", "could not save %s", path);
}

/**
 * Return the guard for the network of the App at work.
 * @return (NetGuard)
 */
NetGuard danger_warden(void) { return app.prof.incognito ? danger_guard_private : danger_guard; }

/**
 * No longer warn of something in windows like those at work, or warn again.
 * @param key (Str) as for danger_pass
 * @param on (bool)
 * @return (void)
 */
void danger_go_on(Str key, bool on) {
    (app.prof.incognito ? danger_pass_private : danger_pass)(key, on);
}

/**
 * Stop or begin to warn of a name that looks like another.
 * @param site (Str) its registrable domain
 * @param on (bool) stop
 * @return (void)
 */
static void pass_alike(Str site, bool on) {
    Buf key = {0};
    buf_puts(&key, S("lookalike "));
    buf_puts(&key, site);
    danger_go_on(buf_str(&key), on);
    buf_free(&key);
}

/**
 * Follow the settings, and find the lists that are on disk.
 * @return (void)
 */
void danger_start(void) {
    char path[PATH_MAX];
    const Map* m = &app.prof.set.trusted;
    danger_switch(app.prof.set.danger);
    danger_only_encrypted(app.prof.set.only_encrypted);
    for (int i = 0; i < DANGER_LISTS; i++)
        if (path_of(path, i))
            danger_open(i, path);
    for (size_t i = 0; i < m->cap; i++)
        if (m->ents[i].used)
            pass_alike(m->ents[i].key, true);
    g_up.start = wall_ms();
}

/**
 * Trust a name that looks like that of a well-known site from now on, or no longer.
 * @param site (Str) its registrable domain
 * @param on (bool)
 * @return (void)
 */
void danger_trust(Str site, bool on) {
    if (on)
        map_set(&app.prof.set.trusted, site, (void*)1);
    else
        map_del(&app.prof.set.trusted, site);
    pass_alike(site, on);
    profile_save_settings(&app.prof);
}

/**
 * Take over the text of a list, if it can be one.
 * @param list (int) below DANGER_LISTS
 * @param t (DangerTable*) made of it, handed over
 * @param bad (size_t) lines in it that make no sense
 * @return (bool)
 */
bool danger_accept(int list, DangerTable* t, size_t bad) {
    char path[PATH_MAX];
    f64 when;
    size_t n = danger_count(t), old = danger_size(list, &when);
    bool ok = n >= sources[list].least && bad <= n / 10;

    ok = ok && (!old || (n >= old / 3 && n / 3 <= old) || wall_ms() - when > STALE);
    if (!ok) {
        danger_free(t);
        return false;
    }
    if (path_of(path, -1)) {
        os_make_dir(path);
        if (path_of(path, list) && !danger_store(t, path))
            LOGW("shell", "could not save %s: %s", path, strerror(errno));
    }
    danger_use(list, t);
    return true;
}

/**
 * Fetch: keep the status; an answer without encryption or from another host counts as none.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    bool from_it = (str_eq(r->raw_url.scheme, S("https")) || has_signed()) &&
                   str_eq(r->raw_url.host, str_c(danger_source(g_up.at - 1)->host));
    g_up.status  = from_it ? r->raw_status : -1;
}

/**
 * Fetch: collect the list, giving up on one that is too long.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void on_data(void* ud, Str s) {
    g_up.too_long |= g_up.text.n + s.n > TEXT_MAX;
    if (g_up.status == 200 && !g_up.too_long)
        buf_puts(&g_up.text, s);
}

/**
 * Fetch: note how it ended; danger_pump does the rest, outside of all network code.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    g_up.req     = NULL;
    g_up.pending = false;
    if (err)
        g_up.status = -1;
    plat_wake();
}

/**
 * Begin with a list.
 * @param list (int) below DANGER_LISTS
 * @return (void)
 */
static void fetch_list(int list) {
    char ours[500];
    snprintf(ours, sizeof ours, "%s%s%s", release_info.lists_url,
             str_ends(str_c(release_info.lists_url), S("/")) ? "" : "/", sources[list].file);
    serial_of(list);
    NetFetch q      = {.method    = S("GET"),
                       .url       = str_c(has_signed() ? ours : sources[list].url),
                       .mode      = MODE_NO_CORS,
                       .cred      = CRED_OMIT,
                       .cache     = CACHE_NO_STORE,
                       .dest      = S("document"),
                       .same_site = true,
                       .priority  = -1};
    NetCallbacks cb = {.headers = on_headers, .data = on_data, .done = on_done};
    g_up.at         = list + 1;
    g_up.pending    = true;
    g_up.too_long   = false;
    g_up.status     = -1;
    NetRequest* r   = net_fetch(browser_net(app.b), &q, &cb);
    if (g_up.pending)
        g_up.req = r;
    if (!r)
        g_up.pending = false;
}

/**
 * Thread: make a table of what came, which can take seconds.
 * @param net (void*) Net, to be told of the end
 * @return (void*) NULL
 */
static void* work(void* net) {
    const int list = g_up.at - 1;
    Str text       = buf_str(&g_up.text);
    ListHead h     = {0};
    g_up.refused   = NULL;
    if (has_signed() && !release_info.has_key)
        g_up.refused = "This build has no key to check the list with.";
    else if (has_signed() && list_read(text, release_info.key, &h, &text, &g_up.refused))
        g_up.refused =
            list_judge(&h, sources[list].file, g_up.serial[list], (i64)(g_up.when / 1e3));
    g_up.came = h.serial;
    if (g_up.refused)
        text = S("");
    g_up.table = danger_compile(text, sources[list].kind, g_up.when, &g_up.bad, &g_up.stop);
    atomic_store(&g_up.ready, true);
    net_nudge(net);
    return NULL;
}

/**
 * Wait for the thread and free the text it worked on.
 * @return (void)
 */
static void work_end(void) {
    pthread_join(g_up.worker, NULL);
    g_up.working = false;
    atomic_store(&g_up.ready, false);
    buf_free(&g_up.text);
}

/**
 * Finish with a list and set the time of its next turn.
 * @param trouble (const char*) what went wrong, before the name of the host; or NULL
 * @return (void)
 */
static void list_end(const char* trouble) {
    int list         = g_up.at - 1;
    Buf why          = {0};
    const char* host = danger_source(list)->host;
    if (trouble)
        buf_printf(&why, "%s %s.", tr(trouble), host);
    if (g_up.refused)
        LOGW("shell", "%s: %s", sources[list].file, g_up.refused);
    g_up.refused = NULL;
    if (trouble || g_up.error_of == list) {
        set_z(&g_up.error, buf_str(&why));
        g_up.error_of = list;
    }
    buf_free(&why);
    buf_free(&g_up.text);
    g_up.at           = 0;
    g_up.wanted[list] = false;
    g_up.due[list]    = wall_ms() + (trouble ? HOUR : sources[list].every);
    settings_reload();
}

/**
 * Go on with the list in hand.
 * @return (void)
 */
static void list_step(void) {
    if (g_up.working) {
        if (!atomic_load(&g_up.ready))
            return;
        work_end();
        const int list = g_up.at - 1;
        const bool ok  = danger_accept(list, g_up.table, g_up.bad);
        g_up.table     = NULL;
        if (ok && g_up.came)
            serial_set(list, g_up.came);
        list_end(ok             ? NULL
                 : g_up.refused ? "The signature or the date is not right of the list from"
                                : "The list made no sense that came from");
        mem_trim();
        return;
    }
    if (g_up.pending && !g_up.too_long)
        return;
    if (g_up.req)
        net_cancel(g_up.req);
    g_up.req     = NULL;
    g_up.pending = false;
    g_up.when    = wall_ms();
    if (g_up.status != 200 || g_up.too_long)
        list_end(g_up.status < 0 ? "No connection to" : "There is no usable list at");
    else {
        g_up.working = !pthread_create(&g_up.worker, NULL, work, browser_net(app.b));
        if (!g_up.working)
            list_end("No memory for the list from");
    }
}

/**
 * Bring the lists up to date when it is time.
 * @return (f64) when to call again, in now_ms() time
 */
f64 danger_pump(void) {
    if (app.prof.incognito)
        return INFINITY;
    if (g_up.at)
        list_step();
    if (g_up.at)
        return now_ms() + LOOK_AGAIN;
    bool agreed = app.prof.set.danger && app.prof.set.danger_fresh && app.prof.dir;
    f64 now = wall_ms(), next = INFINITY;
    if (agreed && !g_up.known) {
        if (now < g_up.start + FIRST_WAIT)
            next = g_up.start + FIRST_WAIT;
        else {
            for (int i = 0; i < DANGER_LISTS; i++)
                if (danger_size(i, &g_up.due[i]))
                    g_up.due[i] = MIN(g_up.due[i], now) + sources[i].every;
            g_up.known = true;
        }
    }
    for (int i = 0; i < DANGER_LISTS && !g_up.at; i++) {
        if (g_up.wanted[i] || (agreed && g_up.known && now >= g_up.due[i]))
            fetch_list(i);
        else if (agreed && g_up.known)
            next = MIN(next, g_up.due[i]);
    }
    return now_ms() + (g_up.at ? LOOK_AGAIN : next - now);
}

/**
 * Fetch all lists now, because the user says so.
 * @return (void)
 */
void danger_update(void) {
    if (!app.b || !browser_net(app.b))
        return;
    set_z(&g_up.error, S(""));
    for (int i = 0; i < DANGER_LISTS; i++)
        g_up.wanted[i] = true;
    plat_wake();
}

/**
 * Tell how the last update went.
 * @param busy (bool*) it is still going on
 * @return (Str) what went wrong; empty when nothing did
 */
Str danger_state(bool* busy) {
    *busy = g_up.at != 0;
    for (int i = 0; i < DANGER_LISTS; i++)
        *busy |= g_up.wanted[i];
    return str_c(g_up.error);
}

/**
 * Stop an update and forget the lists, while the browser is still there.
 * @return (void)
 */
void danger_stop(void) {
    if (g_up.req)
        net_cancel(g_up.req);
    if (g_up.working) {
        atomic_store(&g_up.stop, true);
        work_end();
        danger_free(g_up.table);
    }
    buf_free(&g_up.text);
    free(g_up.error);
    memset(&g_up, 0, sizeof g_up);
    danger_forget();
}
