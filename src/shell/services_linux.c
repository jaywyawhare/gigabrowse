#include "base.h"
#ifndef __ANDROID__
#include "shell.h"
#include "linux_app.h"
#include "linux_bus.h"
#include "livemedia.h"
#include "os.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define NOTE_NAME "org.freedesktop.Notifications"
#define NOTE_PATH "/org/freedesktop/Notifications"
#define GEO_NAME "org.freedesktop.GeoClue2"
#define GEO_MANAGER "/org/freedesktop/GeoClue2/Manager"
#define GEO_CLIENT "org.freedesktop.GeoClue2.Client"
#define GEO_PLACE "org.freedesktop.GeoClue2.Location"
#define BUS_PROPS "org.freedesktop.DBus.Properties"
#define BUS_NAME "org.freedesktop.DBus"
#define BUS_PATH "/org/freedesktop/DBus"
#define NOTE_MAX 32
#define ASK_MAX 16
#define CAM_MAX 8
#define MIC_MAX 16
#define BUF_MAX 4
#define CALL_MS 2000
#define PA_FLOAT 5
#define PA_RECORD 2
#define PA_READY 4
#define PA_FAILED 5
#define PA_GONE 6
#define PA_NONE 0xffffffffu
#define ALSA_CAPTURE 1
#define ALSA_RW 3
#define ALSA_FLOAT 14
#define PW_IN 0
#define PW_AUTO 1
#define PW_MAP 4
#define PW_EVENTS 2

typedef struct Shown {
    u32 key, id;
} Shown;

typedef struct Asked {
    u32 serial, key;
} Asked;

typedef struct Mapped {
    void* p;
    size_t n;
} Mapped;

typedef struct Record {
    CaptureWish wish;
    LiveSource* to;
    pthread_t thread;
    _Atomic int w, h;
    _Atomic f64 fps;
    _Atomic bool over, live;
    int fd, nmap;
    Mapped map[BUF_MAX];
    u32 pix;
    void* audio;
} Record;

typedef struct PulseSpec {
    int format;
    u32 rate;
    u8 channels;
} PulseSpec;

static struct {
    DBusConnection* sys;
    int sysfd;
    bool notes, acts, markup, place;
    Shown shown[NOTE_MAX];
    Asked asked[ASK_MAX];
    char client[128];
} g_svc = {.sysfd = -1};

static struct {
    void *lib, *simple;
    void* (*simple_new)(const char*, const char*, int, const char*, const char*, const PulseSpec*,
                        const void*, const void*, int*);
    int (*simple_read)(void*, void*, size_t, int*);
    void (*simple_free)(void*);
    void* (*loop_new)(void);
    void (*loop_free)(void*);
    void* (*loop_api)(void*);
    int (*loop_iterate)(void*, int, int*);
    void* (*ctx_new)(void*, const char*);
    int (*ctx_connect)(void*, const char*, int, const void*);
    int (*ctx_state)(void*);
    void (*ctx_disconnect)(void*);
    void (*ctx_unref)(void*);
    void* (*src_list)(void*, void (*)(void*, const void*, int, void*), void*);
    void* (*sink_list)(void*, void (*)(void*, const void*, int, void*), void*);
    void* (*sink_named)(void*, const char*, void (*)(void*, const void*, int, void*), void*);
    void (*op_unref)(void*);
    int (*op_state)(void*);
} pulse;

static struct {
    void* lib;
    int (*hint)(int, const char*, void***);
    char* (*hint_get)(void*, const char*);
    int (*hint_free)(void**);
    int (*open)(void**, const char*, int, int);
    int (*set)(void*, int, int, u32, int, int, u32);
    long (*read)(void*, void*, unsigned long);
    int (*close)(void*);
    int (*recover)(void*, int, int);
} alsa;

static struct {
    void* lib;
    void (*init)(int*, char***);
    void* (*loop_new)(const char*, const void*);
    void (*loop_free)(void*);
    int (*loop_start)(void*);
    int (*loop_stop)(void*);
    void (*loop_lock)(void*);
    void (*loop_unlock)(void*);
    void* (*loop_get)(void*);
    void* (*stream_new)(void*, const char*, void*, const void*, void*);
    void (*stream_free)(void*);
    int (*stream_connect)(void*, int, u32, u32, const void**, u32);
    void* (*dequeue)(void*);
    int (*queue)(void*, void*);
} pw;

/**
 * Load symbols of a library.
 * @param name (const char*)
 * @param to (void**)
 * @param names (const char* const*) ends with NULL
 * @return (void*) the library, or NULL
 */
static void* load_lib(const char* name, void** to, const char* const* names) {
    void* lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    size_t n  = 0;
    for (; lib && names[n]; n++)
        if (!(to[n] = dlsym(lib, names[n])))
            lib = NULL;
    return lib;
}

/**
 * Send a call on a bus, free it and wait for the answer.
 * @param c (DBusConnection*)
 * @param m (DBusMessage*)
 * @param ms (int)
 * @return (DBusMessage*) to be freed; NULL when it failed
 */
static DBusMessage* bus_call(DBusConnection* c, DBusMessage* m, int ms) {
    DBusError e;
    DBusMessage* r;
    if (!c || !m)
        return NULL;
    g_dbus.error_init(&e);
    r = g_dbus.connection_send_with_reply_and_block(c, m, ms, &e);
    g_dbus.error_free(&e);
    g_dbus.message_unref(m);
    if (r && g_dbus.message_get_type(r) != T_REPLY) {
        g_dbus.message_unref(r);
        return NULL;
    }
    return r;
}

/**
 * Tell whether a name has an owner.
 * @param c (DBusConnection*)
 * @param name (const char*)
 * @return (bool)
 */
static bool bus_has(DBusConnection* c, const char* name) {
    DBusIter it;
    DBusMessage* m = g_dbus.message_new_method_call(BUS_NAME, BUS_PATH, BUS_NAME, "NameHasOwner");
    if (!m)
        return false;
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, name);
    return bus_take_bool(bus_call(c, m, CALL_MS));
}

/**
 * Copy a Str into a buffer that libdbus may take.
 * @param s (Str)
 * @param out (char*)
 * @param cap (size_t)
 * @return (const char*) out
 */
static const char* clean_text(Str s, char* out, size_t cap) {
    snprintf(out, cap, STR_FMT, STR_ARG(str_cut(s, cap - 1)));
    return bus_clean(out) ? out : "";
}

/**
 * Append a 32-bit integer.
 * @param it (DBusIter*)
 * @param type (int) 'i' or T_U32
 * @param v (int)
 * @return (void)
 */
static void put_int(DBusIter* it, int type, int v) {
    g_dbus.message_iter_append_basic(it, type, &v);
}

/**
 * Return the daemon number of a notification of this run.
 * @param key (u32)
 * @return (u32) 0 when it is gone
 */
static u32 note_id(u32 key) {
    for (int i = 0; i < NOTE_MAX; i++)
        if (g_svc.shown[i].key == key)
            return g_svc.shown[i].id;
    return 0;
}

/**
 * Keep the daemon number of a notification.
 * @param key (u32)
 * @param id (u32)
 * @return (void)
 */
static void note_keep(u32 key, u32 id) {
    int empty = -1;
    for (int i = 0; i < NOTE_MAX; i++) {
        if (g_svc.shown[i].key == key) {
            g_svc.shown[i].id = id;
            return;
        }
        if (empty < 0 && !g_svc.shown[i].key)
            empty = i;
    }
    if (empty >= 0)
        g_svc.shown[empty] = (Shown){key, id};
}

/**
 * Return our key for a daemon number.
 * @param id (u32)
 * @return (u32) 0 when it is not ours
 */
static u32 note_key(u32 id) {
    for (int i = 0; i < NOTE_MAX; i++)
        if (g_svc.shown[i].id == id)
            return g_svc.shown[i].key;
    return 0;
}

/**
 * Forget a notification of this run.
 * @param key (u32)
 * @return (void)
 */
static void note_drop(u32 key) {
    for (int i = 0; i < NOTE_MAX; i++)
        if (g_svc.shown[i].key == key)
            g_svc.shown[i] = (Shown){0};
}

/**
 * Keep a Notify call until the daemon answers.
 * @param serial (u32)
 * @param key (u32)
 * @return (void)
 */
static void note_ask(u32 serial, u32 key) {
    for (int i = 0; i < ASK_MAX; i++)
        if (!g_svc.asked[i].serial) {
            g_svc.asked[i] = (Asked){serial, key};
            return;
        }
}

/**
 * Take the answer of Notify.
 * @param serial (u32)
 * @param m (DBusMessage*)
 * @return (bool) whether it was ours
 */
static bool note_answered(u32 serial, DBusMessage* m) {
    DBusIter it;
    u32 id = 0, key = 0;
    for (int i = 0; i < ASK_MAX; i++)
        if (g_svc.asked[i].serial == serial) {
            key            = g_svc.asked[i].key;
            g_svc.asked[i] = (Asked){0};
            break;
        }
    if (!key)
        return false;
    if (g_dbus.message_get_type(m) == T_REPLY && g_dbus.message_iter_init(m, &it) &&
        g_dbus.message_iter_get_arg_type(&it) == T_U32) {
        g_dbus.message_iter_get_basic(&it, &id);
        note_keep(key, id);
        service_notice(key, NOTICE_SHOWN);
    } else
        service_notice(key, NOTICE_FAILED);
    return true;
}

/**
 * Append the picture of a notification as the image-data hint.
 * @param hints (DBusIter*)
 * @param s (const Surface*)
 * @return (void)
 */
static void put_image(DBusIter* hints, const Surface* s) {
    DBusIter pair, v, st, bytes;
    u8* rgba;
    const u8* raw;
    int w = s->w, h = s->h, stride, bps = 8, ch = 4;
    u32 yes = 1;
    if (w < 1 || h < 1 || w > 512 || h > 512)
        return;
    stride = w * 4;
    rgba   = xmalloc((size_t)stride * (size_t)h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            u32 p = s->px[(size_t)y * (size_t)s->stride + (size_t)x], a = p >> 24;
            u8* o = rgba + (size_t)y * (size_t)stride + (size_t)x * 4;
            u32 r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
            if (a && a != 255) {
                r = MIN(255, (r * 255 + a / 2) / a);
                g = MIN(255, (g * 255 + a / 2) / a);
                b = MIN(255, (b * 255 + a / 2) / a);
            }
            o[0] = (u8)(a ? r : 0);
            o[1] = (u8)(a ? g : 0);
            o[2] = (u8)(a ? b : 0);
            o[3] = (u8)a;
        }
    g_dbus.message_iter_open_container(hints, T_PAIR, NULL, &pair);
    bus_put_text(&pair, "image-data");
    g_dbus.message_iter_open_container(&pair, T_VARIANT, "(iiibiiay)", &v);
    g_dbus.message_iter_open_container(&v, T_STRUCT, NULL, &st);
    put_int(&st, 'i', w);
    put_int(&st, 'i', h);
    put_int(&st, 'i', stride);
    g_dbus.message_iter_append_basic(&st, T_BOOL, &yes);
    put_int(&st, 'i', bps);
    put_int(&st, 'i', ch);
    g_dbus.message_iter_open_container(&st, T_ARRAY, "y", &bytes);
    raw = rgba;
    g_dbus.message_iter_append_fixed_array(&bytes, T_BYTE, &raw, stride * h);
    g_dbus.message_iter_close_container(&st, &bytes);
    g_dbus.message_iter_close_container(&v, &st);
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(hints, &pair);
    free(rgba);
}

/**
 * Write a text so that a daemon which reads markup shows it as it is.
 * @param s (const char*)
 * @param out (char*) room for five times s, and one
 * @return (const char*) out
 */
static const char* unmarked(const char* s, char* out) {
    char* o = out;
    for (; *s; s++) {
        const char* as = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" : NULL;
        if (as)
            o = stpcpy(o, as);
        else
            *o++ = *s;
    }
    *o = 0;
    return out;
}

/**
 * Ask the daemon what it can do.
 * @return (bool)
 */
static bool notes_caps(void) {
    DBusIter it, list;
    DBusMessage* m =
        g_dbus.message_new_method_call(NOTE_NAME, NOTE_PATH, NOTE_NAME, "GetCapabilities");
    DBusMessage* r = bus_call(portal_bus(), m, CALL_MS);
    g_svc.acts     = false;
    g_svc.markup   = false;
    if (!r || !g_dbus.message_iter_init(r, &it) ||
        g_dbus.message_iter_get_arg_type(&it) != T_ARRAY) {
        if (r)
            g_dbus.message_unref(r);
        return false;
    }
    g_dbus.message_iter_recurse(&it, &list);
    while (g_dbus.message_iter_get_arg_type(&list) == T_STRING) {
        const char* cap = bus_get_text(&list);
        g_svc.acts      = g_svc.acts || !strcmp(cap, "actions");
        g_svc.markup    = g_svc.markup || !strcmp(cap, "body-markup");
    }
    g_dbus.message_unref(r);
    return true;
}

/**
 * Services.notify by the desktop notifications daemon.
 * @param key (u32)
 * @param n (const WebNotice*)
 * @param site (Str)
 * @param replaces (u32)
 * @return (bool)
 */
static bool notify(u32 key, const WebNotice* n, Str site, u32 replaces) {
    DBusIter it, actions, hints;
    DBusMessage* m;
    char title[320], body[1020], marked[sizeof body * 5], from[80];
    const char* said;
    u32 old = replaces ? note_id(replaces) : 0, serial;
    int expire;
    u32 hush;
    if (!g_svc.notes || !portal_bus())
        return false;
    m = g_dbus.message_new_method_call(NOTE_NAME, NOTE_PATH, NOTE_NAME, "Notify");
    if (!m)
        return false;
    expire = n->stay ? 0 : -1;
    hush   = n->silent;
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, APP_NAME);
    g_dbus.message_iter_append_basic(&it, T_U32, &old);
    bus_put_text(&it, APP_PROGRAM);
    bus_put_text(&it, clean_text(n->title, title, sizeof title));
    said = clean_text(n->body, body, sizeof body);
    bus_put_text(&it, g_svc.markup ? unmarked(said, marked) : said);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "s", &actions);
    if (g_svc.acts) {
        bus_put_text(&actions, "default");
        bus_put_text(&actions, "");
    }
    g_dbus.message_iter_close_container(&it, &actions);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "{sv}", &hints);
    bus_put_option(&hints, "desktop-entry", T_STRING, &(const char*){APP_PROGRAM});
    bus_put_option(&hints, "category", T_STRING, &(const char*){"im.received"});
    if (site.n)
        bus_put_option(&hints, "x-origin", T_STRING,
                       &(const char*){clean_text(site, from, sizeof from)});
    if (n->silent)
        bus_put_option(&hints, "suppress-sound", T_BOOL, &hush);
    if (n->icon)
        put_image(&hints, n->icon);
    g_dbus.message_iter_close_container(&it, &hints);
    put_int(&it, 'i', expire);
    serial = portal_send(m);
    note_ask(serial, key);
    if (replaces)
        note_drop(replaces);
    return serial != 0;
}

/**
 * Services.unnotify by the desktop notifications daemon.
 * @param key (u32)
 * @return (void)
 */
static void unnotify(u32 key) {
    DBusIter it;
    DBusMessage* m;
    u32 id = note_id(key);
    if (!g_svc.notes || !portal_bus() || !id)
        return;
    m = g_dbus.message_new_method_call(NOTE_NAME, NOTE_PATH, NOTE_NAME, "CloseNotification");
    if (!m)
        return;
    g_dbus.message_iter_init_append(m, &it);
    g_dbus.message_iter_append_basic(&it, T_U32, &id);
    portal_send(m);
    note_drop(key);
}

/**
 * Set a property of the GeoClue client.
 * @param name (const char*)
 * @param type (int)
 * @param value (const void*)
 * @return (bool)
 */
static bool geo_set(const char* name, int type, const void* value) {
    DBusIter it, v;
    const char form[2] = {(char)type, 0};
    DBusMessage* m     = g_dbus.message_new_method_call(GEO_NAME, g_svc.client, BUS_PROPS, "Set");
    DBusMessage* r;
    if (!m)
        return false;
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, GEO_CLIENT);
    bus_put_text(&it, name);
    g_dbus.message_iter_open_container(&it, T_VARIANT, form, &v);
    g_dbus.message_iter_append_basic(&v, type, value);
    g_dbus.message_iter_close_container(&it, &v);
    r = bus_call(g_svc.sys, m, CALL_MS);
    if (r)
        g_dbus.message_unref(r);
    return r != NULL;
}

/**
 * Read a double out of a variant, or NAN.
 * @param it (DBusIter*)
 * @return (f64)
 */
static f64 geo_num(DBusIter* it) {
    f64 v = NAN;
    if (bus_unwrap(it) == T_DOUBLE)
        g_dbus.message_iter_get_basic(it, &v);
    return v;
}

/**
 * Hand a GeoClue location to the pages.
 * @param path (const char*)
 * @return (void)
 */
static void geo_take(const char* path) {
    DBusIter it, list, pair;
    GeoFix f = {.lat          = NAN,
                .lon          = NAN,
                .accuracy     = NAN,
                .alt          = NAN,
                .alt_accuracy = NAN,
                .heading      = NAN,
                .speed        = NAN,
                .when         = wall_ms()};
    DBusMessage* m;
    DBusMessage* r;
    if (!path || path[0] != '/')
        return;
    m = g_dbus.message_new_method_call(GEO_NAME, path, BUS_PROPS, "GetAll");
    if (!m)
        return;
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, GEO_PLACE);
    r = bus_call(g_svc.sys, m, CALL_MS);
    if (!r || !g_dbus.message_iter_init(r, &it) ||
        g_dbus.message_iter_get_arg_type(&it) != T_ARRAY) {
        if (r)
            g_dbus.message_unref(r);
        service_fix(&(GeoFix){.error = 2, .when = wall_ms()});
        return;
    }
    g_dbus.message_iter_recurse(&it, &list);
    for (; g_dbus.message_iter_get_arg_type(&list) == T_PAIR; g_dbus.message_iter_next(&list)) {
        const char* key;
        g_dbus.message_iter_recurse(&list, &pair);
        key = bus_get_text(&pair);
        if (!strcmp(key, "Latitude"))
            f.lat = geo_num(&pair);
        else if (!strcmp(key, "Longitude"))
            f.lon = geo_num(&pair);
        else if (!strcmp(key, "Accuracy"))
            f.accuracy = geo_num(&pair);
        else if (!strcmp(key, "Altitude"))
            f.alt = geo_num(&pair);
        else if (!strcmp(key, "Speed"))
            f.speed = geo_num(&pair);
        else if (!strcmp(key, "Heading"))
            f.heading = geo_num(&pair);
    }
    g_dbus.message_unref(r);
    if (isnan(f.lat) || isnan(f.lon) || isnan(f.accuracy) || f.accuracy < 0)
        service_fix(&(GeoFix){.error = 2, .when = wall_ms()});
    else
        service_fix(&f);
}

/**
 * Ask GeoClue for a client of this program.
 * @return (bool)
 */
static bool geo_client(void) {
    DBusIter it;
    DBusMessage* m;
    DBusMessage* r;
    u32 exact = 8;
    if (g_svc.client[0])
        return true;
    m = g_dbus.message_new_method_call(GEO_NAME, GEO_MANAGER, GEO_NAME ".Manager", "GetClient");
    r = bus_call(g_svc.sys, m, CALL_MS);
    if (!r || !g_dbus.message_iter_init(r, &it)) {
        if (r)
            g_dbus.message_unref(r);
        return false;
    }
    snprintf(g_svc.client, sizeof g_svc.client, "%s", bus_get_text(&it));
    g_dbus.message_unref(r);
    if (g_svc.client[0] != '/')
        return false;
    geo_set("DesktopId", T_STRING, &(const char*){APP_PROGRAM});
    geo_set("RequestedAccuracyLevel", T_U32, &exact);
    g_dbus.bus_add_match(g_svc.sys,
                         "type='signal',interface='org.freedesktop.GeoClue2.Client',"
                         "member='LocationUpdated'",
                         NULL);
    return true;
}

/**
 * Services.locate by GeoClue.
 * @param on (bool)
 * @return (bool)
 */
static bool locate(bool on) {
    DBusMessage* m;
    DBusMessage* r;
    if (!g_svc.place)
        return !on;
    if (!on) {
        if (g_svc.client[0]) {
            m = g_dbus.message_new_method_call(GEO_NAME, g_svc.client, GEO_CLIENT, "Stop");
            r = bus_call(g_svc.sys, m, CALL_MS);
            if (r)
                g_dbus.message_unref(r);
        }
        return true;
    }
    if (!geo_client())
        return false;
    m = g_dbus.message_new_method_call(GEO_NAME, g_svc.client, GEO_CLIENT, "Start");
    r = bus_call(g_svc.sys, m, CALL_MS);
    if (!r)
        return false;
    g_dbus.message_unref(r);
    return true;
}

/**
 * Take a signal or a reply of the session bus.
 * @param message (void*) a DBusMessage
 * @return (void)
 */
void services_news(void* message) {
    DBusMessage* m = message;
    DBusIter it;
    int type   = g_dbus.message_get_type(m);
    u32 serial = type == T_REPLY || type == T_ERROR ? g_dbus.message_get_reply_serial(m) : 0;
    u32 id     = 0, key;
    if (serial && note_answered(serial, m))
        return;
    if (!g_dbus.message_iter_init(m, &it))
        return;
    if (g_dbus.message_is_signal(m, NOTE_NAME, "ActionInvoked") &&
        g_dbus.message_iter_get_arg_type(&it) == T_U32) {
        g_dbus.message_iter_get_basic(&it, &id);
        key = note_key(id);
        if (key) {
            service_notice(key, NOTICE_CLICKED);
            service_notice(key, NOTICE_CLOSED);
            note_drop(key);
        }
    } else if (g_dbus.message_is_signal(m, NOTE_NAME, "NotificationClosed") &&
               g_dbus.message_iter_get_arg_type(&it) == T_U32) {
        g_dbus.message_iter_get_basic(&it, &id);
        key = note_key(id);
        if (key) {
            service_notice(key, NOTICE_CLOSED);
            note_drop(key);
        }
    }
}

/**
 * Take what GeoClue has sent.
 * @return (void)
 */
void services_pump(void) {
    DBusMessage* m;
    DBusIter it;
    if (!g_svc.sys)
        return;
    if (!g_dbus.connection_read_write(g_svc.sys, 0))
        return;
    while (g_svc.sys && (m = g_dbus.connection_pop_message(g_svc.sys))) {
        if (g_dbus.message_is_signal(m, GEO_CLIENT, "LocationUpdated") &&
            g_dbus.message_iter_init(m, &it)) {
            bus_get_text(&it);
            geo_take(bus_get_text(&it));
        }
        g_dbus.message_unref(m);
    }
}

/**
 * Return the descriptor of the system bus.
 * @return (int) -1 without one
 */
int services_fd(void) { return g_svc.sysfd; }

/**
 * Run an ioctl until it is not interrupted.
 * @param fd (int)
 * @param req (unsigned long)
 * @param arg (void*)
 * @return (int)
 */
static int cam_ioctl(int fd, unsigned long req, void* arg) {
    int r;
    do
        r = ioctl(fd, req, arg);
    while (r < 0 && errno == EINTR);
    return r;
}

/**
 * Tell whether a node is a camera that can capture pictures.
 * @param fd (int)
 * @param cap (struct v4l2_capability*)
 * @return (bool)
 */
static bool cam_capable(int fd, struct v4l2_capability* cap) {
    u32 caps;
    if (cam_ioctl(fd, VIDIOC_QUERYCAP, cap))
        return false;
    caps = cap->device_caps ? cap->device_caps : cap->capabilities;
    return (caps & V4L2_CAP_VIDEO_CAPTURE) && (caps & V4L2_CAP_STREAMING);
}

/**
 * Add a size of a camera, keeping the highest rate.
 * @param out (CaptureDevice*)
 * @param w (int)
 * @param h (int)
 * @param fps (f64)
 * @return (void)
 */
static void cam_mode(CaptureDevice* out, int w, int h, f64 fps) {
    int at = 0;
    if (w < 16 || h < 16)
        return;
    while (at < out->n_modes && (out->modes[at].w != w || out->modes[at].h != h))
        at++;
    if (at == CAPTURE_MODES)
        return;
    if (at == out->n_modes)
        out->modes[out->n_modes++] = (LiveFit){w, h, fps};
    else
        out->modes[at].fps = MAX(out->modes[at].fps, fps);
}

/**
 * List the sizes of one pixel format.
 * @param fd (int)
 * @param pix (u32)
 * @param out (CaptureDevice*)
 * @return (void)
 */
static void cam_sizes(int fd, u32 pix, CaptureDevice* out) {
    struct v4l2_frmsizeenum sz = {.pixel_format = pix};
    for (sz.index = 0; !cam_ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &sz); sz.index++) {
        int w = (int)sz.discrete.width, h = (int)sz.discrete.height;
        struct v4l2_frmivalenum iv = {
            .pixel_format = pix, .width = sz.discrete.width, .height = sz.discrete.height};
        f64 fps = 30;
        if (sz.type != V4L2_FRMSIZE_TYPE_DISCRETE) {
            w = (int)sz.stepwise.max_width;
            h = (int)sz.stepwise.max_height;
        }
        for (iv.index = 0; !cam_ioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &iv); iv.index++)
            if (iv.type == V4L2_FRMIVAL_TYPE_DISCRETE && iv.discrete.numerator)
                fps = MAX(fps, (f64)iv.discrete.denominator / iv.discrete.numerator);
        cam_mode(out, w, h, fps);
        if (sz.type != V4L2_FRMSIZE_TYPE_DISCRETE)
            break;
    }
}

/**
 * Fill one camera from an open node.
 * @param fd (int)
 * @param path (const char*)
 * @param out (CaptureDevice*)
 * @return (bool)
 */
static bool cam_fill(int fd, const char* path, CaptureDevice* out) {
    struct v4l2_capability cap = {0};
    struct v4l2_fmtdesc fmt    = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    if (!cam_capable(fd, &cap))
        return false;
    *out = (CaptureDevice){.camera = true, .facing = FACING_UNKNOWN};
    snprintf(out->id, sizeof out->id, "%s", path);
    snprintf(out->label, sizeof out->label, "%s", cap.card[0] ? (char*)cap.card : path);
    for (fmt.index = 0; !cam_ioctl(fd, VIDIOC_ENUM_FMT, &fmt); fmt.index++)
        if (fmt.pixelformat == V4L2_PIX_FMT_YUYV || fmt.pixelformat == V4L2_PIX_FMT_MJPEG ||
            fmt.pixelformat == V4L2_PIX_FMT_RGB24 || fmt.pixelformat == V4L2_PIX_FMT_BGR24)
            cam_sizes(fd, fmt.pixelformat, out);
    if (!out->n_modes)
        cam_mode(out, 640, 480, 30);
    return true;
}

/**
 * Load PulseAudio for listing and recording.
 * @return (bool)
 */
static bool pulse_load(void) {
    static const char* const names[]  = {"pa_mainloop_new",
                                         "pa_mainloop_free",
                                         "pa_mainloop_get_api",
                                         "pa_mainloop_iterate",
                                         "pa_context_new",
                                         "pa_context_connect",
                                         "pa_context_get_state",
                                         "pa_context_disconnect",
                                         "pa_context_unref",
                                         "pa_context_get_source_info_list",
                                         "pa_context_get_sink_info_list",
                                         "pa_context_get_sink_info_by_name",
                                         "pa_operation_unref",
                                         "pa_operation_get_state",
                                         NULL};
    static const char* const simple[] = {"pa_simple_new", "pa_simple_read", "pa_simple_free", NULL};
    if (!pulse.lib)
        pulse.lib = load_lib("libpulse.so.0", (void**)&pulse.loop_new, names);
    if (!pulse.simple)
        pulse.simple = load_lib("libpulse-simple.so.0", (void**)&pulse.simple_new, simple);
    return pulse.lib != NULL;
}

/**
 * Load ALSA for listing and recording.
 * @return (bool)
 */
static bool alsa_load(void) {
    static const char* const names[] = {
        "snd_device_name_hint", "snd_device_name_get_hint", "snd_device_name_free_hint",
        "snd_pcm_open",         "snd_pcm_set_params",       "snd_pcm_readi",
        "snd_pcm_close",        "snd_pcm_recover",          NULL};
    if (alsa.lib)
        return alsa.open != NULL;
    alsa.lib = load_lib("libasound.so.2", (void**)&alsa.hint, names);
    return alsa.lib != NULL;
}

/**
 * Load PipeWire for recording when Pulse is missing.
 * @return (bool)
 */
static bool pw_load(void) {
    static const char* const names[] = {"pw_init",
                                        "pw_thread_loop_new",
                                        "pw_thread_loop_destroy",
                                        "pw_thread_loop_start",
                                        "pw_thread_loop_stop",
                                        "pw_thread_loop_lock",
                                        "pw_thread_loop_unlock",
                                        "pw_thread_loop_get_loop",
                                        "pw_stream_new_simple",
                                        "pw_stream_destroy",
                                        "pw_stream_connect",
                                        "pw_stream_dequeue_buffer",
                                        "pw_stream_queue_buffer",
                                        NULL};
    if (pw.lib)
        return pw.stream_new != NULL;
    pw.lib = load_lib("libpipewire-0.3.so.0", (void**)&pw.init, names);
    return pw.lib != NULL;
}

typedef struct PulseMap {
    u8 channels;
    int map[32];
} PulseMap;

typedef struct PulseVol {
    u8 channels;
    u32 values[32];
} PulseVol;

typedef struct PulseSource {
    const char* name;
    u32 index;
    const char* desc;
    PulseSpec spec;
    PulseMap map;
    u32 module;
    PulseVol volume;
    int mute;
    u32 monitor;
    const char* monitor_name;
} PulseSource;

typedef struct PulseList {
    CaptureDevice* out;
    int max, n;
    void* loop;
} PulseList;

/**
 * Take one Pulse source that is not a monitor of a sink.
 * @param ctx (void*)
 * @param info (const void*)
 * @param eol (int)
 * @param ud (void*) PulseList
 * @return (void)
 */
static void pulse_source(void* ctx, const void* info, int eol, void* ud) {
    PulseList* list      = ud;
    const PulseSource* s = info;
    const char *name, *desc;
    UNUSED(ctx);
    if (eol || !s || list->n >= list->max)
        return;
    name = s->name;
    desc = s->desc;
    if (!name || s->monitor != PA_NONE || s->monitor_name)
        return;
    list->out[list->n] = (CaptureDevice){0};
    snprintf(list->out[list->n].id, sizeof list->out[list->n].id, "%s", name);
    snprintf(list->out[list->n].label, sizeof list->out[list->n].label, "%s", desc ? desc : name);
    list->n++;
}

typedef struct PulseSink {
    const char* name;
    u32 index;
    const char* desc;
    int format;
    u32 rate;
    u8 channels;
} PulseSink;

/**
 * Take one Pulse sink, unless it is in the list.
 * @param ctx (void*)
 * @param info (const void*)
 * @param eol (int)
 * @param ud (void*) PulseList
 * @return (void)
 */
static void pulse_sink(void* ctx, const void* info, int eol, void* ud) {
    PulseList* list    = ud;
    const PulseSink* s = info;
    UNUSED(ctx);
    if (eol || !s || !s->name || list->n >= list->max)
        return;
    for (int i = 0; i < list->n; i++)
        if (!strcmp(list->out[i].id, s->name))
            return;
    CaptureDevice* d = &list->out[list->n++];
    *d               = (CaptureDevice){.output = true, .channels = s->channels};
    snprintf(d->id, sizeof d->id, "%s", s->name);
    snprintf(d->label, sizeof d->label, "%s", s->desc ? s->desc : s->name);
}

/**
 * Wait until a Pulse context is ready or has failed.
 * @param loop (void*)
 * @param ctx (void*)
 * @return (bool)
 */
static bool pulse_ready(void* loop, void* ctx) {
    for (int i = 0; i < 200; i++) {
        int state = pulse.ctx_state(ctx);
        if (state == PA_READY)
            return true;
        if (state == PA_FAILED || state == PA_GONE)
            return false;
        pulse.loop_iterate(loop, 1, NULL);
    }
    return false;
}

/**
 * Run one of the lists of a Pulse context to its end.
 * @param loop (void*)
 * @param op (void*) may be NULL
 * @return (void)
 */
static void pulse_finish(void* loop, void* op) {
    for (int i = 0; op && pulse.op_state(op) == 0 && i < 200; i++)
        pulse.loop_iterate(loop, 1, NULL);
    if (op)
        pulse.op_unref(op);
}

/**
 * List the Pulse sources that can record, or the sinks, the default one first.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @param sinks (bool)
 * @return (int)
 */
static int pulse_devices(CaptureDevice* out, int max, bool sinks) {
    PulseList list = {.out = out, .max = max};
    void* ctx;
    if (!pulse_load() || !pulse.loop_new || max < 1)
        return 0;
    list.loop = pulse.loop_new();
    ctx       = list.loop ? pulse.ctx_new(pulse.loop_api(list.loop), APP_NAME) : NULL;
    if (!ctx || pulse.ctx_connect(ctx, NULL, 0, NULL) < 0 || !pulse_ready(list.loop, ctx)) {
        if (ctx)
            pulse.ctx_unref(ctx);
        if (list.loop)
            pulse.loop_free(list.loop);
        return 0;
    }
    if (sinks) {
        pulse_finish(list.loop, pulse.sink_named(ctx, "@DEFAULT_SINK@", pulse_sink, &list));
        pulse_finish(list.loop, pulse.sink_list(ctx, pulse_sink, &list));
    } else
        pulse_finish(list.loop, pulse.src_list(ctx, pulse_source, &list));
    pulse.ctx_disconnect(ctx);
    pulse.ctx_unref(ctx);
    pulse.loop_free(list.loop);
    return list.n;
}

/**
 * List ALSA capture devices.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int alsa_mics(CaptureDevice* out, int max) {
    void** hints = NULL;
    int n        = 0;
    if (!alsa_load() || alsa.hint(-1, "pcm", &hints) || !hints)
        return 0;
    for (int i = 0; hints[i] && n < max; i++) {
        char *name = alsa.hint_get(hints[i], "NAME"), *ioid = alsa.hint_get(hints[i], "IOID");
        char* desc = alsa.hint_get(hints[i], "DESC");
        if (name && (!ioid || !strcmp(ioid, "Input")) && strcmp(name, "null")) {
            out[n] = (CaptureDevice){0};
            snprintf(out[n].id, sizeof out[n].id, "%s", name);
            snprintf(out[n].label, sizeof out[n].label, "%s", desc ? desc : name);
            n++;
        }
        free(name);
        free(ioid);
        free(desc);
    }
    alsa.hint_free(hints);
    return n;
}

/**
 * Tell whether PipeWire is there to record from.
 * @return (bool)
 */
static bool pw_up(void) {
    const char *run = getenv("PIPEWIRE_RUNTIME_DIR"), *remote = getenv("PIPEWIRE_REMOTE");
    char path[256];
    if (!pw_load())
        return false;
    if (!run || !run[0])
        run = getenv("XDG_RUNTIME_DIR");
    if (!run || !run[0])
        return false;
    snprintf(path, sizeof path, "%s/%s", run, remote && remote[0] ? remote : "pipewire-0");
    return access(path, F_OK) == 0;
}

/**
 * List one PipeWire microphone when that is the backend that is running.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int pw_mics(CaptureDevice* out, int max) {
    if (max < 1 || !pw_up())
        return 0;
    out[0] = (CaptureDevice){0};
    snprintf(out[0].id, sizeof out[0].id, "pipewire");
    snprintf(out[0].label, sizeof out[0].label, "Microphone");
    return 1;
}

/**
 * List cameras under /dev/video.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int cam_list(CaptureDevice* out, int max) {
    int n = 0;
    for (int i = 0; i < 64 && n < max; i++) {
        char path[32];
        int fd;
        snprintf(path, sizeof path, "/dev/video%d", i);
        fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (cam_fill(fd, path, &out[n]))
            n++;
        close(fd);
    }
    return n;
}

/**
 * Services.devices: cameras of V4L2, then microphones of Pulse, PipeWire or ALSA.
 * @param out (CaptureDevice*)
 * @param max (int)
 * @return (int)
 */
static int devices(CaptureDevice* out, int max) {
    int n = cam_list(out, max);
    if (n < max) {
        int m = pulse_devices(out + n, max - n, false);
        if (!m)
            m = alsa_mics(out + n, max - n);
        if (!m)
            m = pw_mics(out + n, max - n);
        n += m;
    }
    return n + pulse_devices(out + n, max - n, true);
}

/**
 * Services.access: the browser asks; Linux has no further dialog of its own.
 * @param what (Permission)
 * @param ask (bool)
 * @return (PermState)
 */
static PermState access_to(Permission what, bool ask) {
    CaptureDevice one;
    UNUSED(ask);
    if (what == PERM_CAMERA)
        return cam_list(&one, 1) ? PERM_ALLOW : PERM_BLOCK;
    if (what == PERM_MICROPHONE) {
        if (pulse_devices(&one, 1, false) || alsa_mics(&one, 1) || pw_mics(&one, 1))
            return PERM_ALLOW;
        return PERM_BLOCK;
    }
    return PERM_BLOCK;
}

/**
 * Convert one YUYV pair into two premultiplied pixels.
 * @param y0 (int)
 * @param u (int)
 * @param y1 (int)
 * @param v (int)
 * @param a (u32*)
 * @param b (u32*)
 * @return (void)
 */
static void yuyv_pair(int y0, int u, int y1, int v, u32* a, u32* b) {
    int d = u - 128, e = v - 128;
    int ys[2]  = {y0, y1};
    u32* os[2] = {a, b};
    for (int i = 0; i < 2; i++) {
        int c  = ys[i] - 16;
        int r  = CLAMP((298 * c + 409 * e + 128) >> 8, 0, 255);
        int g  = CLAMP((298 * c - 100 * d - 208 * e + 128) >> 8, 0, 255);
        int bl = CLAMP((298 * c + 516 * d + 128) >> 8, 0, 255);
        *os[i] = 0xff000000u | (u32)r << 16 | (u32)g << 8 | (u32)bl;
    }
}

/**
 * Turn a decoded picture into a frame for the source.
 * @param r (Record*)
 * @param s (Surface*) taken
 * @return (void)
 */
static void cam_give(Record* r, Surface* s) {
    MediaFrame* f;
    if (!s || r->over) {
        surface_free(s);
        return;
    }
    f = live_frame_new(s, now_ms() / 1000);
    live_picture(r->to, f);
    media_frame_unref(f);
}

/**
 * Copy a YUYV, RGB or BGR buffer into a surface.
 * @param r (Record*)
 * @param p (const u8*)
 * @param n (size_t)
 * @param w (int)
 * @param h (int)
 * @return (Surface*) or NULL
 */
static Surface* cam_unpack(Record* r, const u8* p, size_t n, int w, int h) {
    Surface* s = surface_new(w, h);
    if (!s)
        return NULL;
    if (r->pix == V4L2_PIX_FMT_YUYV && n >= (size_t)w * (size_t)h * 2) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x += 2) {
                const u8* q = p + ((size_t)y * (size_t)w + (size_t)x) * 2;
                yuyv_pair(q[0], q[1], q[2], q[3], &s->px[(size_t)y * (size_t)s->stride + (size_t)x],
                          &s->px[(size_t)y * (size_t)s->stride + (size_t)x + 1]);
            }
    } else if ((r->pix == V4L2_PIX_FMT_RGB24 || r->pix == V4L2_PIX_FMT_BGR24) &&
               n >= (size_t)w * (size_t)h * 3) {
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                const u8* q = p + ((size_t)y * (size_t)w + (size_t)x) * 3;
                u32 R = r->pix == V4L2_PIX_FMT_RGB24 ? q[0] : q[2], G = q[1];
                u32 B = r->pix == V4L2_PIX_FMT_RGB24 ? q[2] : q[0];
                s->px[(size_t)y * (size_t)s->stride + (size_t)x] =
                    0xff000000u | R << 16 | G << 8 | B;
            }
    } else {
        surface_free(s);
        return NULL;
    }
    return s;
}

/**
 * Decode an MJPEG buffer into a surface.
 * @param p (const u8*)
 * @param n (size_t)
 * @return (Surface*) or NULL
 */
static Surface* cam_jpeg(const u8* p, size_t n) {
    Image* im = image_decode((Str){(const char*)p, n});
    Surface* s;
    if (!im || im->nframes < 1 || !im->frames[0].s) {
        image_free(im);
        return NULL;
    }
    s = surface_new(im->frames[0].s->w, im->frames[0].s->h);
    if (s)
        for (int y = 0; y < s->h; y++)
            memcpy(s->px + (size_t)y * (size_t)s->stride,
                   im->frames[0].s->px + (size_t)y * (size_t)im->frames[0].s->stride,
                   (size_t)s->w * 4);
    image_free(im);
    return s;
}

/**
 * Choose a pixel format and size for a wish.
 * @param fd (int)
 * @param wish (const CaptureWish*)
 * @param fmt (struct v4l2_format*)
 * @return (bool)
 */
static bool cam_choose(int fd, const CaptureWish* wish, struct v4l2_format* fmt) {
    CaptureDevice has = {0};
    LiveFit need      = {wish->w ? wish->w : 640, wish->h ? wish->h : 480,
                         wish->fps > 0 ? wish->fps : 30};
    int at;
    static const u32 prefs[] = {V4L2_PIX_FMT_MJPEG, V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_RGB24,
                                V4L2_PIX_FMT_BGR24};
    cam_fill(fd, wish->device, &has);
    at = live_mode_pick(has.modes, has.n_modes, &need);
    if (at >= 0) {
        need.w = has.modes[at].w;
        need.h = has.modes[at].h;
    }
    *fmt = (struct v4l2_format){.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    for (size_t i = 0; i < ARRAY_LEN(prefs); i++) {
        fmt->fmt.pix.width       = (u32)need.w;
        fmt->fmt.pix.height      = (u32)need.h;
        fmt->fmt.pix.pixelformat = prefs[i];
        fmt->fmt.pix.field       = V4L2_FIELD_ANY;
        if (!cam_ioctl(fd, VIDIOC_S_FMT, fmt) && fmt->fmt.pix.pixelformat == prefs[i])
            return true;
    }
    return !cam_ioctl(fd, VIDIOC_G_FMT, fmt);
}

/**
 * Map the buffers of a camera.
 * @param r (Record*)
 * @return (bool)
 */
static bool cam_maps(Record* r) {
    struct v4l2_requestbuffers req = {
        .count = BUF_MAX, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    if (cam_ioctl(r->fd, VIDIOC_REQBUFS, &req) || req.count < 2)
        return false;
    r->nmap = (int)MIN(req.count, BUF_MAX);
    for (int i = 0; i < r->nmap; i++) {
        struct v4l2_buffer buf = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = (u32)i};
        if (cam_ioctl(r->fd, VIDIOC_QUERYBUF, &buf))
            return false;
        r->map[i].n = buf.length;
        r->map[i].p =
            mmap(NULL, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, r->fd, buf.m.offset);
        if (r->map[i].p == MAP_FAILED)
            return false;
        if (cam_ioctl(r->fd, VIDIOC_QBUF, &buf))
            return false;
    }
    return true;
}

/**
 * Open a camera and start streaming.
 * @param r (Record*)
 * @return (bool)
 */
static bool cam_open(Record* r) {
    struct v4l2_format fmt = {0};
    int type               = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    r->fd                  = open(r->wish.device, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (r->fd < 0 || !cam_choose(r->fd, &r->wish, &fmt) || !cam_maps(r))
        return false;
    r->pix = fmt.fmt.pix.pixelformat;
    r->w   = (int)fmt.fmt.pix.width;
    r->h   = (int)fmt.fmt.pix.height;
    return !cam_ioctl(r->fd, VIDIOC_STREAMON, &type);
}

/**
 * Take one picture from the camera.
 * @param r (Record*)
 * @return (void)
 */
static void cam_grab(Record* r) {
    struct v4l2_buffer buf = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    Surface* s             = NULL;
    if (cam_ioctl(r->fd, VIDIOC_DQBUF, &buf) || buf.index >= (u32)r->nmap)
        return;
    if (r->pix == V4L2_PIX_FMT_MJPEG)
        s = cam_jpeg(r->map[buf.index].p, buf.bytesused);
    else
        s = cam_unpack(r, r->map[buf.index].p, buf.bytesused, r->w, r->h);
    cam_ioctl(r->fd, VIDIOC_QBUF, &buf);
    cam_give(r, s);
}

/**
 * Close a camera and its maps.
 * @param r (Record*)
 * @return (void)
 */
static void cam_close(Record* r) {
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (r->fd >= 0)
        cam_ioctl(r->fd, VIDIOC_STREAMOFF, &type);
    for (int i = 0; i < r->nmap; i++)
        if (r->map[i].p && r->map[i].p != MAP_FAILED)
            munmap(r->map[i].p, r->map[i].n);
    if (r->fd >= 0)
        close(r->fd);
    r->fd   = -1;
    r->nmap = 0;
}

/**
 * Record from Pulse until stopped.
 * @param r (Record*)
 * @return (bool)
 */
static bool pulse_record(Record* r) {
    PulseSpec spec = {PA_FLOAT, LIVE_RATE, 1};
    int err        = 0;
    const char* id = r->wish.device[0] ? r->wish.device : NULL;
    f32 pcm[480];
    if (!pulse.simple_new)
        return false;
    r->audio =
        pulse.simple_new(NULL, APP_NAME, PA_RECORD, id, "microphone", &spec, NULL, NULL, &err);
    if (!r->audio)
        return false;
    r->live = true;
    while (!r->over) {
        if (pulse.simple_read(r->audio, pcm, sizeof pcm, &err) < 0)
            break;
        live_sound(r->to, pcm, 480, 1);
    }
    pulse.simple_free(r->audio);
    r->audio = NULL;
    return true;
}

/**
 * Record from ALSA until stopped.
 * @param r (Record*)
 * @return (bool)
 */
static bool alsa_record(Record* r) {
    void* pcm = NULL;
    f32 buf[480];
    const char* id = r->wish.device[0] ? r->wish.device : "default";
    if (alsa.open(&pcm, id, ALSA_CAPTURE, 0) ||
        alsa.set(pcm, ALSA_FLOAT, ALSA_RW, 1, LIVE_RATE, 1, 100000)) {
        if (pcm)
            alsa.close(pcm);
        return false;
    }
    r->audio = pcm;
    r->live  = true;
    while (!r->over) {
        long n = alsa.read(pcm, buf, 480);
        if (n == -EPIPE)
            alsa.recover(pcm, (int)n, 1);
        else if (n < 0)
            break;
        else
            live_sound(r->to, buf, (int)n, 1);
    }
    alsa.close(pcm);
    r->audio = NULL;
    return true;
}

typedef struct PipeRec {
    Record* r;
    void *loop, *stream;
} PipeRec;

/**
 * PipeWire: take one buffer of sound.
 * @param ud (void*) PipeRec
 * @return (void)
 */
static void pw_process(void* ud) {
    PipeRec* p    = ud;
    void* buf     = pw.dequeue(p->stream);
    void* spa     = buf ? *(void**)buf : NULL;
    u32 n_datas   = spa ? *(u32*)((char*)spa + 4) : 0;
    void* data    = n_datas && spa ? *(void**)((char*)spa + 16) : NULL;
    void* chunk   = data ? *(void**)((char*)data + 32) : NULL;
    void* samples = data ? *(void**)((char*)data + 24) : NULL;
    u32 off = chunk ? *(u32*)chunk : 0, size = chunk ? *(u32*)((char*)chunk + 4) : 0;
    if (samples && size >= sizeof(f32) && !p->r->over)
        live_sound(p->r->to, (f32*)((char*)samples + off), (int)(size / sizeof(f32)), 1);
    if (buf)
        pw.queue(p->stream, buf);
}

/**
 * Record from PipeWire until stopped.
 * @param r (Record*)
 * @return (bool)
 */
static bool pw_record(Record* r) {
    static const u8 pod[] = {
        0x80, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0x03, 0x00, 0x04, 0x00, 0x03, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00,
        0x03, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x1b, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00,
        0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x80, 0xbb, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x04, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x04, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    PipeRec p             = {.r = r};
    u8 ev[96]             = {0};
    const void* params[1] = {pod};
    if (!pw_load())
        return false;
    pw.init(NULL, NULL);
    p.loop = pw.loop_new("gigabrowse-mic", NULL);
    if (!p.loop || pw.loop_start(p.loop))
        return false;
    *(u32*)ev          = PW_EVENTS;
    *(void**)(ev + 64) = pw_process;
    pw.loop_lock(p.loop);
    p.stream = pw.stream_new(pw.loop_get(p.loop), "microphone", NULL, ev, &p);
    if (!p.stream || pw.stream_connect(p.stream, PW_IN, PA_NONE, PW_AUTO | PW_MAP, params, 1)) {
        pw.loop_unlock(p.loop);
        if (p.stream)
            pw.stream_free(p.stream);
        pw.loop_stop(p.loop);
        pw.loop_free(p.loop);
        return false;
    }
    pw.loop_unlock(p.loop);
    r->live = true;
    while (!r->over)
        os_sleep(10);
    pw.loop_lock(p.loop);
    pw.stream_free(p.stream);
    pw.loop_unlock(p.loop);
    pw.loop_stop(p.loop);
    pw.loop_free(p.loop);
    return true;
}

/**
 * Send pictures until the recording is stopped.
 * @param ud (void*) Record
 * @return (void*)
 */
static void* record_run(void* ud) {
    Record* r = ud;
    if (r->wish.what == PERM_MICROPHONE) {
        bool ok = (pulse_load() && pulse_record(r)) || (alsa_load() && alsa_record(r)) ||
                  (pw_load() && pw_record(r));
        if (!ok) {
            live_over(r->to);
            r->over = true;
        }
        return NULL;
    }
    if (!cam_open(r)) {
        live_over(r->to);
        cam_close(r);
        r->over = true;
        return NULL;
    }
    r->live = true;
    while (!r->over) {
        struct pollfd f = {r->fd, POLLIN, 0};
        if (r->w != 0 && (r->wish.w != r->w || r->wish.h != r->h) && r->wish.what == PERM_CAMERA) {
            cam_close(r);
            if (!cam_open(r))
                break;
        }
        if (poll(&f, 1, 50) > 0)
            cam_grab(r);
    }
    cam_close(r);
    if (!r->over)
        live_over(r->to);
    return NULL;
}

/**
 * Services.record: a camera of V4L2 or a microphone of Pulse, PipeWire or ALSA.
 * @param wish (const CaptureWish*)
 * @param to (LiveSource*)
 * @return (void*) Record, or NULL
 */
static void* record(const CaptureWish* wish, LiveSource* to) {
    Record* r;
    if (wish->what != PERM_CAMERA && wish->what != PERM_MICROPHONE)
        return NULL;
    if (wish->what == PERM_CAMERA && !wish->device[0])
        return NULL;
    r       = xcalloc(1, sizeof *r);
    r->fd   = -1;
    r->wish = *wish;
    r->to   = live_ref(to);
    r->w    = wish->w;
    r->h    = wish->h;
    r->fps  = wish->fps;
    if (pthread_create(&r->thread, NULL, record_run, r)) {
        live_unref(r->to);
        free(r);
        return NULL;
    }
    for (int i = 0; i < 50 && !r->live && !r->over; i++)
        os_sleep(10);
    if (!r->live) {
        r->over = true;
        pthread_join(r->thread, NULL);
        live_unref(r->to);
        free(r);
        return NULL;
    }
    return r;
}

/**
 * Services.resize: ask the camera thread for another size.
 * @param recording (void*)
 * @param wish (const CaptureWish*)
 * @return (void)
 */
static void resize(void* recording, const CaptureWish* wish) {
    Record* r = recording;
    if (!r || r->wish.what != PERM_CAMERA)
        return;
    r->wish.w   = wish->w;
    r->wish.h   = wish->h;
    r->wish.fps = wish->fps;
}

/**
 * Services.stop.
 * @param recording (void*)
 * @return (void)
 */
static void stop(void* recording) {
    Record* r = recording;
    r->over   = true;
    pthread_join(r->thread, NULL);
    live_unref(r->to);
    free(r);
}

/**
 * Connect to the system bus for GeoClue.
 * @return (void)
 */
static void geo_start(void) {
    DBusError e;
    if (g_svc.sys || !bus_load())
        return;
    g_dbus.error_init(&e);
    g_svc.sys = g_dbus.bus_get_private(1, &e);
    g_dbus.error_free(&e);
    if (!g_svc.sys)
        return;
    g_dbus.connection_set_exit_on_disconnect(g_svc.sys, 0);
    if (!g_dbus.connection_get_unix_fd(g_svc.sys, &g_svc.sysfd))
        g_svc.sysfd = -1;
    g_svc.place = bus_has(g_svc.sys, GEO_NAME) || geo_client();
}

/**
 * Leave the system bus and stop locating.
 * @return (void)
 */
void services_stop(void) {
    if (g_svc.place)
        locate(false);
    if (g_svc.sys) {
        g_dbus.connection_close(g_svc.sys);
        g_dbus.connection_unref(g_svc.sys);
    }
    g_svc.sys       = NULL;
    g_svc.sysfd     = -1;
    g_svc.place     = false;
    g_svc.client[0] = 0;
}

/**
 * Have Linux answer from now on, each service only when its backend is there.
 * @return (void)
 */
void services_linux(void) {
    CaptureDevice one;
    if (portal_bus() && bus_load() && notes_caps()) {
        g_svc.notes = true;
        g_dbus.bus_add_match(portal_bus(),
                             "type='signal',interface='org.freedesktop.Notifications'", NULL);
        services.notify   = notify;
        services.unnotify = unnotify;
    }
    geo_start();
    if (g_svc.place)
        services.locate = locate;
    if (cam_list(&one, 1) || pulse_devices(&one, 1, false) || alsa_mics(&one, 1) ||
        pw_mics(&one, 1) || pulse_devices(&one, 1, true)) {
        services.devices = devices;
        services.access  = access_to;
        services.record  = record;
        services.resize  = resize;
        services.stop    = stop;
    }
}
#else
/**
 * Take a signal of the session bus: none on a phone.
 * @param message (void*)
 * @return (void)
 */
void services_news(void* message) { UNUSED(message); }

/**
 * Take what the system bus has sent: nothing on a phone.
 * @return (void)
 */
void services_pump(void) {}

/**
 * Return the descriptor of the system bus.
 * @return (int) -1
 */
int services_fd(void) { return -1; }

/**
 * Leave the system bus: nothing on a phone.
 * @return (void)
 */
void services_stop(void) {}

/**
 * Have Linux answer: a phone keeps the refusals.
 * @return (void)
 */
void services_linux(void) {}
#endif
