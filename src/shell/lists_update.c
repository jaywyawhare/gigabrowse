#include "filter.h"
#include "window_priv.h"
#include "os.h"
#include <limits.h>
#include <math.h>
#include <openssl/evp.h>
#include <stdio.h>

#define LIST_BYTES_MAX (32u << 20)
#define HOUR 3600e3
#define DAY (24 * HOUR)
#define LOOK_AGAIN 300.
#define FIRST_WAIT 25e3
#define STALE (30 * DAY)
#define GROWTH_SPARE (1u << 20)
#define VALIDATOR_MAX 200
#define AGENT "Mozilla/5.0"

#define UASSETS "https://ublockorigin.github.io/uAssets/"
#define ADGUARD "https://filters.adtidy.org/extension/ublock/filters/"

static const ListSource sources[] = {
    {"easylist.txt", "EasyList", "Ads", "https://easylist.to/easylist/easylist.txt", LIST_BASE, 4,
     false, false},
    {"easyprivacy.txt", "EasyPrivacy", "Trackers", "https://easylist.to/easylist/easyprivacy.txt",
     LIST_BASE, 4, false, false},
    {"ublock-filters.txt", "uBlock filters", "Ads that need more than EasyList",
     UASSETS "filters/filters.min.txt", LIST_BASE, 2, true, false},
    {"ublock-privacy.txt", "uBlock filters, privacy", "Trackers", UASSETS "filters/privacy.min.txt",
     LIST_BASE, 4, true, false},
    {"ublock-quick-fixes.txt", "uBlock filters, quick fixes", "What changes from day to day",
     UASSETS "filters/quick-fixes.min.txt", LIST_BASE, 1, true, false},
    {"ublock-unbreak.txt", "uBlock filters, unbreak", "Exceptions that keep sites working",
     UASSETS "filters/unbreak.min.txt", LIST_BASE, 2, true, false},
    {"cookies-easylist.txt", "EasyList cookie notices", "Cookie notices",
     UASSETS "thirdparties/easylist-cookies.txt", LIST_COOKIES, 7, false, false},
    {"cookies-ublock.txt", "uBlock filters, cookie notices", "Cookie notices",
     UASSETS "filters/annoyances-cookies.txt", LIST_COOKIES, 7, true, false},
    {"region-zh.txt", "AdGuard Chinese", "Chinese", ADGUARD "224.txt", LIST_REGION, 5, false, true},
    {"region-nl.txt", "AdGuard Dutch", "Dutch", ADGUARD "8.txt", LIST_REGION, 5, false, true},
    {"region-fr.txt", "AdGuard French", "French", ADGUARD "16.txt", LIST_REGION, 5, false, true},
    {"region-de.txt", "AdGuard German", "German", ADGUARD "6.txt", LIST_REGION, 5, false, true},
    {"region-in.txt", "IndianList", "Hindi and other languages of India",
     "https://easylist-downloads.adblockplus.org/indianlist.txt", LIST_REGION, 4, false, false},
    {"region-ja.txt", "AdGuard Japanese", "Japanese", ADGUARD "7.txt", LIST_REGION, 5, false, true},
    {"region-ru.txt", "AdGuard Russian", "Russian", ADGUARD "1.txt", LIST_REGION, 5, false, true},
    {"region-es.txt", "AdGuard Spanish/Portuguese", "Spanish and Portuguese", ADGUARD "9.txt",
     LIST_REGION, 5, false, true},
    {"region-tr.txt", "AdGuard Turkish", "Turkish", ADGUARD "13.txt", LIST_REGION, 5, false, true},
};

enum { SOURCES = ARRAY_LEN(sources) };

typedef struct Seen {
    f64 tried;
    char *etag, *modified;
} Seen;

static const char* g_mirror;

static struct {
    f64 due[SOURCES];
    bool known;
    f64 start;
    bool wanted[SOURCES];
    Buf got[SOURCES];
    int at;
    bool some;
    bool loud;
    NetRequest* req;
    int status;
    bool pending, too_long;
    char* error;
    Buf url;
    bool read, asked_new;
    Seen seen[SOURCES], fresh[SOURCES];
} g_up;

/**
 * Return a list that can be fetched.
 * @param i (int)
 * @return (const ListSource*) NULL behind the last
 */
const ListSource* lists_source(int i) { return i >= 0 && i < SOURCES ? &sources[i] : NULL; }

/**
 * Find a list that can be fetched by the name of its file.
 * @param file (Str)
 * @return (const ListSource*) NULL: the user has put the file there
 */
const ListSource* lists_source_of(Str file) {
    for (int i = 0; i < SOURCES; i++)
        if (str_eq(file, str_c(sources[i].file)))
            return &sources[i];
    return NULL;
}

/**
 * Tell whether the user wants a list: the common ones come with the consent, the others one by one.
 * @param s (const ListSource*)
 * @return (bool)
 */
bool lists_wanted(const ListSource* s) {
    return s->group == LIST_BASE || map_has(&app_home()->prof.set.list_extras, str_c(s->file));
}

/**
 * Have the lists fetched from another place, for a test with a server of its own.
 * @param base (const char*) the address before the name of the file, kept; NULL: their own
 * @return (void)
 */
void lists_mirror(const char* base) { g_mirror = base; }

/**
 * Return the address of a list.
 * @param i (int)
 * @return (Str) borrowed until the next call
 */
static Str list_url(int i) {
    g_up.url.n = 0;
    buf_printf(&g_up.url, "%s%s", g_mirror ? g_mirror : sources[i].url,
               g_mirror ? sources[i].file : "");
    return buf_str(&g_up.url);
}

/**
 * Forget the validators of an answer.
 * @param s (Seen*)
 * @return (void)
 */
static void seen_drop(Seen* s) {
    free(s->etag);
    free(s->modified);
    s->etag = s->modified = NULL;
}

/**
 * Take the part of a text up to a mark, and move behind it.
 * @param rest (Str*)
 * @param mark (char)
 * @return (Str)
 */
static Str cut(Str* rest, char mark) {
    const ptrdiff_t e = str_find_ch(*rest, mark);
    const Str out     = str_sub(*rest, 0, e < 0 ? rest->n : (size_t)e);
    *rest             = str_sub(*rest, out.n + 1, rest->n);
    return out;
}

/**
 * Read when each list was last asked for, and what its server said of it then.
 * @return (void)
 */
static void seen_read(void) {
    char path[PATH_MAX];
    Buf b = {0};
    if (g_up.read || !lists_path(path, "fetched"))
        return;
    g_up.read = true;
    file_read(path, &b);
    for (Str rest = buf_str(&b); rest.n;) {
        Str line            = cut(&rest, '\n');
        const ListSource* s = lists_source_of(cut(&line, '\t'));
        if (!s)
            continue;
        Seen* to = &g_up.seen[s - sources];
        for (Str digits = cut(&line, '\t'); digits.n && digits.p[0] >= '0' && digits.p[0] <= '9';
             digits     = str_sub(digits, 1, digits.n))
            to->tried = to->tried * 10 + (digits.p[0] - '0');
        set_z(&to->etag, cut(&line, '\t'));
        set_z(&to->modified, line);
    }
    buf_free(&b);
}

/**
 * Write what seen_read reads, in place of what was there.
 * @return (void)
 */
static void seen_write(void) {
    char path[PATH_MAX], part[PATH_MAX], dir[PATH_MAX];
    Buf b = {0};
    if (!lists_path(dir, "") || !lists_path(path, "fetched") || !lists_path(part, "fetched.part"))
        return;
    for (int i = 0; i < SOURCES; i++) {
        const Seen* s = &g_up.seen[i];
        if (s->tried > 0 || s->etag || s->modified)
            buf_printf(&b, "%s\t%.0f\t%s\t%s\n", sources[i].file, s->tried, s->etag ? s->etag : "",
                       s->modified ? s->modified : "");
    }
    os_make_dir(dir);
    if (!file_write(part, buf_str(&b)) || !os_rename(part, path))
        os_remove(part);
    buf_free(&b);
}

/**
 * Tell whether the checksum of a list is right: MD5 of its text without the line that has it, with
 * no line empty and none ending in a carriage return.
 * @param text (Str)
 * @return (bool) false also when there is none
 */
static bool checksum_right(Str text) {
    const ptrdiff_t at = str_find(str_sub(text, 0, 4096), S("! Checksum: "));
    if (at < 0 || (at > 0 && text.p[at - 1] != '\n'))
        return false;
    Str want            = str_sub(text, (size_t)at + 12, text.n);
    const ptrdiff_t end = str_find_ch(want, '\n');
    if (end < 0)
        return false;
    const size_t behind = (size_t)at + 12 + (size_t)end + 1;
    want                = str_trim(str_sub(want, 0, (size_t)end));
    Buf b               = {0};
    for (size_t i = 0; i < text.n; i++) {
        if (i == (size_t)at)
            i = behind;
        if (i < text.n && text.p[i] != '\r' && !(text.p[i] == '\n' && b.n && b.p[b.n - 1] == '\n'))
            buf_putc(&b, text.p[i]);
    }
    u8 sum[EVP_MAX_MD_SIZE], text64[EVP_MAX_MD_SIZE * 2];
    unsigned n = 0;
    bool ok    = EVP_Digest(b.p, b.n, sum, &n, EVP_md5(), NULL) == 1;
    if (ok) {
        const int len = EVP_EncodeBlock(text64, sum, (int)n);
        Str is        = str_n((const char*)text64, (size_t)len);
        while (is.n && is.p[is.n - 1] == '=')
            is.n--;
        while (want.n && want.p[want.n - 1] == '=')
            want.n--;
        ok = str_eq(is, want);
    }
    buf_free(&b);
    return ok;
}

/**
 * Tell whether a text reads like rules: UTF-8 without zeros, and few lines that look like a page or
 * like prose.
 * @param text (Str)
 * @return (bool) false also when there is no rule at all
 */
static bool mostly_rules(Str text) {
    size_t rules = 0, odd = 0;
    if (memchr(text.p, 0, text.n) || !utf8_valid(text))
        return false;
    for (Str rest = text; rest.n;) {
        const Str line = str_trim(cut(&rest, '\n'));
        if (!line.n || line.p[0] == '!' || line.p[0] == '[')
            continue;
        rules++;
        odd += line.p[0] == '<' || (str_find_ch(line, ' ') >= 0 && str_find_ch(line, '#') < 0 &&
                                    str_find_ch(line, '$') < 0);
    }
    return rules && odd * 4 <= rules;
}

/**
 * Tell whether a text can be the list that a source says it is.
 * @param s (const ListSource*) or NULL
 * @param text (Str)
 * @return (bool)
 */
bool lists_plausible(const ListSource* s, Str text) {
    const Str head = str_sub(text, 0, 1024);
    const bool is  = str_find(head, S("[Adblock")) >= 0 || str_starts(head, S("! Title:"));
    return is && text.n && (text.p[0] == '[' || text.p[0] == '!') && mostly_rules(text) &&
           (!s || !s->checked || checksum_right(text));
}

/**
 * Tell how old the file of a list is and how large.
 * @param i (int)
 * @param size (size_t*)
 * @return (f64) wall_ms of its last change, 0 when it is not there
 */
static f64 file_age(int i, size_t* size) {
    char path[PATH_MAX];
    OsStat st;
    *size = 0;
    if (!lists_path(path, sources[i].file) || !os_stat(path, &st))
        return 0;
    *size = (size_t)st.size;
    return floor(st.mtime / 1000) * 1000;
}

/**
 * Keep what a server says of its list, if it can be written in a line.
 * @param out (char**)
 * @param h (const Headers*)
 * @param name (Str)
 * @return (void)
 */
static void keep_validator(char** out, const Headers* h, Str name) {
    const Str v = headers_get(h, name);
    free(*out);
    *out = v.n && v.n <= VALIDATOR_MAX && str_find_ch(v, '\t') < 0 && str_find_ch(v, '\n') < 0
               ? str_dupz(v)
               : NULL;
}

/**
 * Fetch: keep the status; an answer without encryption or from another host counts as none.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    UNUSED(ud);
    const int i   = g_up.at - 1;
    const Str url = list_url(i);
    const bool from_it =
        str_eq(r->raw_url.scheme, str_starts(url, S("https:")) ? S("https") : S("http")) &&
        str_eq(r->raw_url.host, url_host_of(url));
    g_up.status = from_it ? r->raw_status : -1;
    keep_validator(&g_up.fresh[i].etag, &r->raw_headers, S("ETag"));
    keep_validator(&g_up.fresh[i].modified, &r->raw_headers, S("last-modified"));
}

/**
 * Fetch: collect the list, giving up on one that is too long.
 * @param ud (void*)
 * @param s (Str)
 * @return (void)
 */
static void on_data(void* ud, Str s) {
    UNUSED(ud);
    Buf* b = &g_up.got[g_up.at - 1];
    g_up.too_long |= b->n + s.n > LIST_BYTES_MAX;
    if (g_up.status == 200 && !g_up.too_long)
        buf_puts(b, s);
}

/**
 * Fetch: note how it ended; lists_pump does the rest, outside of all network code.
 * @param ud (void*)
 * @param err (const char*)
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    UNUSED(ud);
    g_up.req     = NULL;
    g_up.pending = false;
    if (err)
        g_up.status = -1;
    plat_wake();
}

/**
 * Begin with a list: nothing is sent that tells who asks, and only what changed is wanted.
 * @param i (int)
 * @return (void)
 */
static void fetch_list(int i) {
    seen_read();
    Seen* s = &g_up.seen[i];
    size_t size;
    Headers h = {0};
    headers_add(&h, S("user-agent"), S(AGENT));
    g_up.asked_new = file_age(i, &size) > 0 && (s->etag || s->modified);
    if (g_up.asked_new && s->etag && *s->etag)
        headers_add(&h, S("if-none-match"), str_c(s->etag));
    if (g_up.asked_new && s->modified && *s->modified)
        headers_add(&h, S("if-modified-since"), str_c(s->modified));
    s->tried = wall_ms();
    seen_write();
    seen_drop(&g_up.fresh[i]);
    NetFetch q      = {.method    = S("GET"),
                       .url       = list_url(i),
                       .headers   = &h,
                       .mode      = MODE_NO_CORS,
                       .cred      = CRED_OMIT,
                       .cache     = CACHE_NO_STORE,
                       .dest      = S("document"),
                       .same_site = true,
                       .priority  = -1};
    NetCallbacks cb = {.headers = on_headers, .data = on_data, .done = on_done};
    g_up.at         = i + 1;
    g_up.pending    = true;
    g_up.too_long   = false;
    g_up.some       = true;
    g_up.status     = -1;
    g_up.got[i].n   = 0;
    NetRequest* r   = net_fetch(browser_net(app.b), &q, &cb);
    headers_free(&h);
    if (g_up.pending)
        g_up.req = r;
    if (!r)
        g_up.pending = false;
}

/**
 * Tell why what came cannot take the place of the list there is.
 * @param i (int)
 * @return (const char*) NULL when it can
 */
static const char* list_trouble(int i) {
    const Buf* b = &g_up.got[i];
    size_t old;
    const f64 when = file_age(i, &old);
    if (g_up.status < 0)
        return "No connection to";
    if (g_up.status == 304 && g_up.asked_new)
        return NULL;
    if (g_up.status != 200 || g_up.too_long)
        return "There is no usable list at";
    const bool odd_size =
        old && wall_ms() - when < STALE && (b->n < old / 3 || b->n > old * 4 + GROWTH_SPARE);
    return !lists_plausible(&sources[i], buf_str(b)) || odd_size
               ? "The list made no sense that came from"
               : NULL;
}

/**
 * Look at what came for the list in hand, and set the time of its next turn.
 * @return (void)
 */
static void list_end(void) {
    const int i = g_up.at - 1;
    if (g_up.req)
        net_cancel(g_up.req);
    g_up.req            = NULL;
    g_up.pending        = false;
    const char* trouble = list_trouble(i);
    if (trouble) {
        Buf why       = {0};
        const Str who = url_host_of(list_url(i));
        buf_free(&g_up.got[i]);
        buf_printf(&why, "%s " STR_FMT ".", tr(trouble), STR_ARG(who));
        set_z(&g_up.error, buf_str(&why));
        buf_free(&why);
    } else if (g_up.status == 304) {
        char path[PATH_MAX];
        if (lists_path(path, sources[i].file))
            os_touch(path);
    }
    g_up.at        = 0;
    g_up.wanted[i] = false;
    g_up.due[i]    = wall_ms() + (trouble ? DAY : sources[i].days * DAY);
}

/**
 * Take over what a round has brought.
 * @return (void)
 */
static void round_end(void) {
    int n = 0;
    for (int i = 0; i < SOURCES; i++) {
        if (g_up.got[i].n && lists_accept(sources[i].file, buf_str(&g_up.got[i]))) {
            seen_drop(&g_up.seen[i]);
            g_up.seen[i].etag     = g_up.fresh[i].etag;
            g_up.seen[i].modified = g_up.fresh[i].modified;
            g_up.fresh[i]         = (Seen){0};
            n++;
        }
        buf_free(&g_up.got[i]);
    }
    seen_write();
    const bool bad = g_up.error && *g_up.error;
    if (g_up.loud && app_front())
        win_toast(app_front(), bad ? g_up.error : "Filter lists updated", 0);
    g_up.some = g_up.loud = false;
    if (n)
        lists_expect();
    settings_reload();
}

/**
 * Work out when each list is due: from the age of its file, and never within a day of the last try.
 * @return (void)
 */
static void dates_read(void) {
    size_t size;
    seen_read();
    for (int i = 0; i < SOURCES; i++) {
        const f64 when = file_age(i, &size), tried = g_up.seen[i].tried, now = wall_ms();
        const f64 by_file = when > 0 ? MIN(when, now) + sources[i].days * DAY : 0;
        g_up.due[i]       = MAX(by_file, tried > 0 ? MIN(tried, now) + DAY : 0);
    }
    g_up.known = true;
}

/**
 * Bring the lists up to date when it is time.
 * @return (f64) when to call again, in now_ms() time
 */
f64 lists_pump(void) {
    if (app.prof.incognito)
        return INFINITY;
    if (g_up.at && g_up.pending && !g_up.too_long)
        return now_ms() + LOOK_AGAIN;
    if (g_up.at)
        list_end();
    const bool agreed = app.prof.set.block && app.prof.set.lists_fresh && app.prof.dir;
    const f64 now     = wall_ms();
    f64 next          = INFINITY;
    if (!g_up.start)
        g_up.start = now;
    if (agreed && !g_up.known) {
        if (now < g_up.start + FIRST_WAIT)
            next = g_up.start + FIRST_WAIT;
        else
            dates_read();
    }
    for (int i = 0; i < SOURCES && !g_up.at; i++) {
        const bool own = agreed && g_up.known && lists_wanted(&sources[i]);
        if (own && now < g_up.due[i])
            next = MIN(next, g_up.due[i]);
        if (g_up.wanted[i] || (own && now >= g_up.due[i] && lists_is_on(str_c(sources[i].file))))
            fetch_list(i);
    }
    if (!g_up.at && g_up.some)
        round_end();
    return now_ms() + (g_up.at ? LOOK_AGAIN : next - now);
}

/**
 * Fetch the lists that the user wants now, because he says so.
 * @return (void)
 */
void lists_update(void) {
    const App* home = app_home();
    const bool can  = home->b && browser_net(home->b) && home->prof.dir;
    set_z(&g_up.error, can ? S("") : S("This profile is not saved on disk."));
    for (int i = 0; i < SOURCES && can; i++)
        g_up.wanted[i] = lists_wanted(&sources[i]) && lists_is_on(str_c(sources[i].file));
    g_up.loud = can;
    plat_wake();
}

/**
 * Agree that the lists are fetched and kept up to date, or no longer.
 * @param on (bool)
 * @return (void)
 */
void lists_agree(bool on) {
    Profile* p = &app_home()->prof;
    if (p->set.lists_fresh == on)
        return;
    p->set.lists_fresh = on;
    profile_save_settings(p);
    if (on) {
        set_z(&g_up.error, S(""));
        seen_read();
        for (int i = 0; i < SOURCES; i++)
            g_up.seen[i].tried = 0;
        dates_read();
        g_up.loud = true;
    } else
        lists_stop();
    plat_wake();
}

/**
 * Want one of the lists that do not come by themselves, or no longer.
 * @param file (Str)
 * @param on (bool)
 * @return (void)
 */
static void extra_set(Str file, bool on) {
    Profile* p = &app_home()->prof;
    if (on)
        map_set(&p->set.list_extras, file, (void*)1);
    else
        map_del(&p->set.list_extras, file);
    lists_switch(file, on);
}

/**
 * Want the lists of a kind, or one of a region, or no longer.
 * @param group (ListGroup)
 * @param file (Str) of a region; else empty
 * @param on (bool)
 * @return (void)
 */
void lists_want(ListGroup group, Str file, bool on) {
    size_t size;
    for (int i = 0; i < SOURCES; i++) {
        if (sources[i].group != group || (file.n && !str_eq(file, str_c(sources[i].file))))
            continue;
        extra_set(str_c(sources[i].file), on);
        if (on && app_home()->prof.set.lists_fresh && !file_age(i, &size)) {
            g_up.wanted[i] = true;
            g_up.loud      = true;
        } else if (!on)
            g_up.wanted[i] = false;
    }
    profile_save_settings(&app_home()->prof);
    plat_wake();
}

/**
 * Tell how the last update went.
 * @param busy (bool*) it is still going on
 * @return (Str) what went wrong; empty when nothing did
 */
Str lists_state(bool* busy) {
    *busy = g_up.at != 0;
    for (int i = 0; i < SOURCES; i++)
        *busy |= g_up.wanted[i];
    return str_c(g_up.error);
}

/**
 * Stop an update and drop what it has brought.
 * @return (void)
 */
void lists_stop(void) {
    if (g_up.req)
        net_cancel(g_up.req);
    for (int i = 0; i < SOURCES; i++) {
        buf_free(&g_up.got[i]);
        seen_drop(&g_up.seen[i]);
        seen_drop(&g_up.fresh[i]);
    }
    buf_free(&g_up.url);
    free(g_up.error);
    memset(&g_up, 0, sizeof g_up);
}
