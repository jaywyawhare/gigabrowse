#include "linux_app.h"
#include "linux_bus.h"
#include "appinfo.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define PLAY_NAME "org.mpris.MediaPlayer2.gigabrowse"
#define PLAY_PATH "/org/mpris/MediaPlayer2"
#define PLAY_ROOT "org.mpris.MediaPlayer2"
#define PLAY_PLAYER "org.mpris.MediaPlayer2.Player"
#define PLAY_LIST "org.mpris.MediaPlayer2.TrackList"
#define PLAY_PROPS "org.freedesktop.DBus.Properties"
#define PLAY_TRACK "/org/mpris/MediaPlayer2/track/1"
#define PLAY_NONE "/org/mpris/MediaPlayer2/TrackList/NoTrack"
#define NAME_PRIMARY 1
#define NAME_NO_QUEUE 4
#define TEXT_MAX 401

#ifndef __ANDROID__
static struct {
    DBusConnection* c;
    int fd;
    bool have;
    f64 at;
    NowPlaying n;
    char title[TEXT_MAX], artist[TEXT_MAX], album[TEXT_MAX];
} g_play = {.fd = -1};

#define RO(name, type) "<property name=\"" name "\" type=\"" type "\" access=\"read\"/>"
#define RW(name, type) "<property name=\"" name "\" type=\"" type "\" access=\"readwrite\"/>"
#define BARE(name) "<method name=\"" name "\"/>"
#define IN(type) "<arg type=\"" type "\" direction=\"in\"/>"
#define OUT(type) "<arg type=\"" type "\" direction=\"out\"/>"
#define ONE(name, args) "<method name=\"" name "\">" args "</method>"
#define TELLS(name, args) "<signal name=\"" name "\">" args "</signal>"
#define ARG(type) "<arg type=\"" type "\"/>"
#define FACE(name) "<interface name=\"org." name "\">"

static const char introspect[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">"
    "<node>" FACE("mpris.MediaPlayer2") BARE("Raise") BARE("Quit") RO("CanQuit", "b") RO(
        "CanRaise", "b") RO("HasTrackList", "b") RO("Identity", "s") RO("DesktopEntry", "s")
        RO("SupportedUriSchemes", "as") RO("SupportedMimeTypes", "as") "</interface>" FACE(
            "mpris.MediaPlayer2.Player") BARE("Next") BARE("Previous") BARE("Pause")
            BARE("PlayPause") BARE("Stop") BARE("Play") ONE("Seek", IN("x")) ONE(
                "SetPosition", IN("o") IN("x")) ONE("OpenUri", IN("s")) TELLS("Seeked", ARG("x"))
                RO("PlaybackStatus", "s") RW("LoopStatus", "s") RW("Rate", "d") RO(
                    "Metadata", "a{sv}") RW("Volume", "d") RO("Position", "x")
                    RO("MinimumRate", "d") RO("MaximumRate", "d") RO("CanGoNext", "b") RO(
                        "CanGoPrevious", "b")
                        RO("CanPlay", "b") RO("CanPause", "b") RO("CanSeek", "b") RO(
                            "CanControl", "b") "</interface>" FACE("mpris.MediaPlayer2.TrackList")
                            ONE("GetTracksMetadata", IN("ao") OUT("aa{sv}")) ONE(
                                "AddTrack",
                                IN("s")
                                    IN("o")
                                        IN("b")) ONE("RemoveTrack",
                                                     IN("o")) ONE("GoTo", IN("o"))
                                TELLS("TrackListReplaced", ARG("ao") ARG("o")) TELLS(
                                    "TrackAdded",
                                    ARG("a{sv}") ARG("o")) TELLS("TrackRemoved", ARG("o"))
                                    TELLS("TrackMetadataChanged", ARG("o") ARG("a{sv}")) RO(
                                        "Tracks",
                                        "ao") RO("CanEditTracks",
                                                 "b") "</interface>" FACE("freedesktop.DBus."
                                                                          "Properties")
                                        ONE("Get", IN("s") IN("s")
                                                       OUT("v")) ONE("GetAll", IN("s") OUT("a{sv}"))
                                            ONE("Set", IN("s") IN("s") IN("v")) "</interface>" FACE(
                                                "freedesktop.DBus.Introspectable")
                                                ONE("Introspect", OUT("s")) "</interface></node>";

/**
 * Copy a text that libdbus may take.
 * @param out (char*)
 * @param cap (size_t)
 * @param s (Str)
 * @return (void)
 */
static void keep_text(char* out, size_t cap, Str s) {
    snprintf(out, cap, STR_FMT, STR_ARG(str_cut(s, cap - 1)));
    if (!bus_clean(out))
        out[0] = 0;
}

/**
 * Append a number.
 * @param it (DBusIter*)
 * @param type (int)
 * @param v (const void*)
 * @return (void)
 */
static void put_basic(DBusIter* it, int type, const void* v) {
    g_dbus.message_iter_append_basic(it, type, v);
}

/**
 * Append a variant that holds one simple value.
 * @param it (DBusIter*)
 * @param type (int)
 * @param v (const void*)
 * @return (void)
 */
static void put_var(DBusIter* it, int type, const void* v) {
    DBusIter in;
    const char form[2] = {(char)type, 0};
    g_dbus.message_iter_open_container(it, T_VARIANT, form, &in);
    put_basic(&in, type, v);
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Append a variant that holds a text.
 * @param it (DBusIter*)
 * @param s (const char*)
 * @return (void)
 */
static void put_var_text(DBusIter* it, const char* s) { put_var(it, T_STRING, &s); }

/**
 * Append a variant that holds a boolean.
 * @param it (DBusIter*)
 * @param on (bool)
 * @return (void)
 */
static void put_var_bool(DBusIter* it, bool on) {
    int v = on;
    put_var(it, T_BOOL, &v);
}

/**
 * Append a variant that holds a list of one text, or of none.
 * @param it (DBusIter*)
 * @param s (const char*) NULL: empty
 * @return (void)
 */
static void put_var_list(DBusIter* it, const char* s) {
    DBusIter in, list;
    g_dbus.message_iter_open_container(it, T_VARIANT, "as", &in);
    g_dbus.message_iter_open_container(&in, T_ARRAY, "s", &list);
    if (s && *s)
        bus_put_text(&list, s);
    g_dbus.message_iter_close_container(&in, &list);
    g_dbus.message_iter_close_container(it, &in);
}

/**
 * Return where playback is now, in seconds.
 * @return (f64)
 */
static f64 at_now(void) {
    f64 t = g_play.have ? g_play.n.time : 0;
    if (g_play.have && g_play.n.playing)
        t += (now_ms() - g_play.at) / 1000 * g_play.n.rate;
    return MAX(t, 0);
}

/**
 * Return where playback is now, in microseconds.
 * @return (i64)
 */
static i64 at_us(void) { return (i64)(at_now() * 1000000); }

/**
 * Tell whether a title has a length that can be sought.
 * @return (bool)
 */
static bool ends(void) {
    return g_play.have && isfinite(g_play.n.duration) && g_play.n.duration > 0;
}

/**
 * Write the names of what plays.
 * @param it (DBusIter*) an array of {sv}
 * @return (void)
 */
static void put_metadata(DBusIter* it) {
    DBusIter v;
    const char *track = g_play.have ? PLAY_TRACK : PLAY_NONE, *title = g_play.title,
               *album = g_play.album;
    i64 length        = ends() ? (i64)(g_play.n.duration * 1000000) : 0;
    bus_put_option(it, "mpris:trackid", T_PATH, &track);
    if (g_play.have) {
        bus_put_option(it, "xesam:title", T_STRING, &title);
        g_dbus.message_iter_open_container(it, T_PAIR, NULL, &v);
        bus_put_text(&v, "xesam:artist");
        put_var_list(&v, g_play.artist);
        g_dbus.message_iter_close_container(it, &v);
        bus_put_option(it, "xesam:album", T_STRING, &album);
        if (ends())
            bus_put_option(it, "mpris:length", 'x', &length);
    }
}

/**
 * Write one property of the root.
 * @param name (const char*)
 * @param out (DBusIter*)
 * @return (bool) false when there is none of that name
 */
static bool root_property(const char* name, DBusIter* out) {
    if (!strcmp(name, "CanQuit") || !strcmp(name, "CanRaise"))
        put_var_bool(out, true);
    else if (!strcmp(name, "HasTrackList"))
        put_var_bool(out, true);
    else if (!strcmp(name, "Identity"))
        put_var_text(out, APP_NAME);
    else if (!strcmp(name, "DesktopEntry"))
        put_var_text(out, APP_ID);
    else if (!strcmp(name, "SupportedUriSchemes") || !strcmp(name, "SupportedMimeTypes"))
        put_var_list(out, NULL);
    else
        return false;
    return true;
}

/**
 * Write whether a control of the player is offered.
 * @param name (const char*)
 * @param out (DBusIter*)
 * @return (bool) false when there is none of that name
 */
static bool player_can(const char* name, DBusIter* out) {
    if (!strcmp(name, "CanGoNext"))
        put_var_bool(out, g_play.have && playing_key_on(KEY_OF_NEXT, &g_play.n));
    else if (!strcmp(name, "CanGoPrevious"))
        put_var_bool(out, g_play.have && playing_key_on(KEY_OF_PREVIOUS, &g_play.n));
    else if (!strcmp(name, "CanPlay") || !strcmp(name, "CanPause") || !strcmp(name, "CanControl"))
        put_var_bool(out, g_play.have);
    else if (!strcmp(name, "CanSeek"))
        put_var_bool(out, g_play.have && playing_key_on(KEY_OF_SEEK, &g_play.n));
    else
        return false;
    return true;
}

/**
 * Write one property of the player.
 * @param name (const char*)
 * @param out (DBusIter*)
 * @return (bool) false when there is none of that name
 */
static bool player_property(const char* name, DBusIter* out) {
    const char* status = !g_play.have ? "Stopped" : g_play.n.playing ? "Playing" : "Paused";
    const char* loop   = g_play.have && g_play.n.loop ? "Track" : "None";
    f64 rate           = g_play.have && g_play.n.rate > 0 ? g_play.n.rate : 1;
    f64 volume         = !g_play.have || g_play.n.muted ? 0 : g_play.n.volume;
    f64 least = 0.0625, most = 16;
    i64 pos = at_us();
    DBusIter v, list;
    if (!strcmp(name, "PlaybackStatus"))
        put_var_text(out, status);
    else if (!strcmp(name, "LoopStatus"))
        put_var_text(out, loop);
    else if (!strcmp(name, "Rate"))
        put_var(out, T_DOUBLE, &rate);
    else if (!strcmp(name, "Volume"))
        put_var(out, T_DOUBLE, &volume);
    else if (!strcmp(name, "MinimumRate"))
        put_var(out, T_DOUBLE, &least);
    else if (!strcmp(name, "MaximumRate"))
        put_var(out, T_DOUBLE, &most);
    else if (!strcmp(name, "Position"))
        put_var(out, 'x', &pos);
    else if (!strcmp(name, "Metadata")) {
        g_dbus.message_iter_open_container(out, T_VARIANT, "a{sv}", &v);
        g_dbus.message_iter_open_container(&v, T_ARRAY, "{sv}", &list);
        put_metadata(&list);
        g_dbus.message_iter_close_container(&v, &list);
        g_dbus.message_iter_close_container(out, &v);
    } else
        return player_can(name, out);
    return true;
}

/**
 * Write the identifiers of the tracks that are known.
 * @param it (DBusIter*) an array of object paths
 * @return (void)
 */
static void put_track_ids(DBusIter* it) {
    const char* track = PLAY_TRACK;
    if (g_play.have)
        put_basic(it, T_PATH, &track);
}

/**
 * Write one property of the track list.
 * @param name (const char*)
 * @param out (DBusIter*)
 * @return (bool) false when there is none of that name
 */
static bool list_property(const char* name, DBusIter* out) {
    DBusIter v, list;
    if (!strcmp(name, "Tracks")) {
        g_dbus.message_iter_open_container(out, T_VARIANT, "ao", &v);
        g_dbus.message_iter_open_container(&v, T_ARRAY, "o", &list);
        put_track_ids(&list);
        g_dbus.message_iter_close_container(&v, &list);
        g_dbus.message_iter_close_container(out, &v);
    } else if (!strcmp(name, "CanEditTracks"))
        put_var_bool(out, false);
    else
        return false;
    return true;
}

/**
 * Write one property of the player or of the root.
 * @param face (const char*)
 * @param name (const char*)
 * @param out (DBusIter*)
 * @return (bool) false when there is none of that name
 */
static bool property(const char* face, const char* name, DBusIter* out) {
    if (!strcmp(face, PLAY_ROOT))
        return root_property(name, out);
    if (!strcmp(face, PLAY_PLAYER))
        return player_property(name, out);
    if (!strcmp(face, PLAY_LIST))
        return list_property(name, out);
    return false;
}

/**
 * Write every property of an interface.
 * @param face (const char*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool properties_all(const char* face, DBusIter* out) {
    static const char* const root[]   = {"CanQuit",           "CanRaise",     "HasTrackList",
                                         "Identity",          "DesktopEntry", "SupportedUriSchemes",
                                         "SupportedMimeTypes"};
    static const char* const player[] = {
        "PlaybackStatus", "LoopStatus",  "Rate",        "Metadata",  "Volume",
        "Position",       "MinimumRate", "MaximumRate", "CanGoNext", "CanGoPrevious",
        "CanPlay",        "CanPause",    "CanSeek",     "CanControl"};
    static const char* const tracks[] = {"Tracks", "CanEditTracks"};
    const char* const* names          = !strcmp(face, PLAY_ROOT)     ? root
                                        : !strcmp(face, PLAY_PLAYER) ? player
                                        : !strcmp(face, PLAY_LIST)   ? tracks
                                                                     : NULL;
    size_t n                          = names == root     ? ARRAY_LEN(root)
                                        : names == player ? ARRAY_LEN(player)
                                        : names == tracks ? ARRAY_LEN(tracks)
                                                          : 0;
    DBusIter list, pair;
    if (!names)
        return false;
    g_dbus.message_iter_open_container(out, T_ARRAY, "{sv}", &list);
    for (size_t i = 0; i < n; i++) {
        g_dbus.message_iter_open_container(&list, T_PAIR, NULL, &pair);
        bus_put_text(&pair, names[i]);
        property(face, names[i], &pair);
        g_dbus.message_iter_close_container(&list, &pair);
    }
    g_dbus.message_iter_close_container(out, &list);
    return true;
}

/**
 * Tell those who listen that properties have changed.
 * @param face (const char*)
 * @return (void)
 */
static void changed(const char* face) {
    DBusMessage* m;
    DBusIter it, empty;
    if (!g_play.c)
        return;
    m = g_dbus.message_new_signal(PLAY_PATH, PLAY_PROPS, "PropertiesChanged");
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, face);
    properties_all(face, &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "s", &empty);
    g_dbus.message_iter_close_container(&it, &empty);
    g_dbus.connection_send(g_play.c, m, NULL);
    g_dbus.message_unref(m);
}

/**
 * Tell those who listen that playback jumped.
 * @return (void)
 */
static void seeked(void) {
    DBusMessage* m;
    DBusIter it;
    i64 pos = at_us();
    if (!g_play.c)
        return;
    m = g_dbus.message_new_signal(PLAY_PATH, PLAY_PLAYER, "Seeked");
    g_dbus.message_iter_init_append(m, &it);
    put_basic(&it, 'x', &pos);
    g_dbus.connection_send(g_play.c, m, NULL);
    g_dbus.message_unref(m);
}

/**
 * Read a 64-bit integer and go on.
 * @param it (DBusIter*)
 * @param out (i64*)
 * @return (bool)
 */
static bool take_i64(DBusIter* it, i64* out) {
    if (bus_unwrap(it) != 'x')
        return false;
    g_dbus.message_iter_get_basic(it, out);
    g_dbus.message_iter_next(it);
    return true;
}

/**
 * Read a number and go on.
 * @param it (DBusIter*)
 * @param out (f64*)
 * @return (bool)
 */
static bool take_f64(DBusIter* it, f64* out) {
    if (bus_unwrap(it) != T_DOUBLE)
        return false;
    g_dbus.message_iter_get_basic(it, out);
    g_dbus.message_iter_next(it);
    return true;
}

/**
 * Set a property of the player that it can change.
 * @param name (const char*)
 * @param in (DBusIter*)
 * @return (bool)
 */
static bool player_set(const char* name, DBusIter* in) {
    f64 v = 0;
    if (!g_play.have)
        return false;
    if (!strcmp(name, "Volume") && take_f64(in, &v)) {
        playing_command(AV_VOLUME, v < 0 ? 0 : v);
        return true;
    }
    if (!strcmp(name, "Rate") && take_f64(in, &v)) {
        if (v == 0)
            playing_key(KEY_OF_PAUSE, 0);
        else
            playing_command(AV_RATE, v);
        return true;
    }
    if (!strcmp(name, "LoopStatus") && bus_unwrap(in) == T_STRING) {
        const char* s = bus_get_text(in);
        if (!strcmp(s, "None") || !strcmp(s, "Track")) {
            playing_command(AV_LOOP, !strcmp(s, "Track"));
            return true;
        }
    }
    return false;
}

/**
 * Write metadata of one track that was asked for.
 * @param out (DBusIter*) an array of a{sv}
 * @param id (const char*)
 * @return (void)
 */
static void put_track_meta(DBusIter* out, const char* id) {
    DBusIter map;
    const char* track = id;
    g_dbus.message_iter_open_container(out, T_ARRAY, "{sv}", &map);
    if (g_play.have && !strcmp(id, PLAY_TRACK))
        put_metadata(&map);
    else
        bus_put_option(&map, "mpris:trackid", T_PATH, &track);
    g_dbus.message_iter_close_container(out, &map);
}

/**
 * Do what a method of the track list asks.
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool tracks_call(const char* call, DBusIter* in, DBusIter* out) {
    DBusIter ids, maps;
    if (!strcmp(call, "GoTo"))
        return g_play.have;
    if (!strcmp(call, "AddTrack") || !strcmp(call, "RemoveTrack"))
        return false;
    if (strcmp(call, "GetTracksMetadata") || g_dbus.message_iter_get_arg_type(in) != T_ARRAY)
        return false;
    g_dbus.message_iter_recurse(in, &ids);
    g_dbus.message_iter_open_container(out, T_ARRAY, "a{sv}", &maps);
    while (g_dbus.message_iter_get_arg_type(&ids) == T_PATH) {
        const char* id = "";
        g_dbus.message_iter_get_basic(&ids, &id);
        put_track_meta(&maps, id);
        g_dbus.message_iter_next(&ids);
    }
    g_dbus.message_iter_close_container(out, &maps);
    return true;
}

/**
 * Do what a method of the player asks.
 * @param call (const char*)
 * @param in (DBusIter*)
 * @return (bool)
 */
static bool player_call(const char* call, DBusIter* in) {
    static const struct {
        const char* name;
        PlayKey key;
    } keys[] = {{"Play", KEY_OF_PLAY}, {"Pause", KEY_OF_PAUSE}, {"PlayPause", KEY_OF_TOGGLE},
                {"Stop", KEY_OF_STOP}, {"Next", KEY_OF_NEXT},   {"Previous", KEY_OF_PREVIOUS}};

    i64 v = 0;
    for (size_t i = 0; i < ARRAY_LEN(keys); i++)
        if (!strcmp(call, keys[i].name)) {
            playing_key(keys[i].key, 0);
            return true;
        }
    if (!strcmp(call, "Seek") && take_i64(in, &v)) {
        playing_command(AV_SKIP, v / 1000000.);
        seeked();
        return true;
    }
    if (!strcmp(call, "SetPosition")) {
        const char* track = bus_get_text(in);
        if (!take_i64(in, &v))
            return false;
        if (g_play.have && !strcmp(track, PLAY_TRACK)) {
            playing_key(KEY_OF_SEEK, v / 1000000.);
            seeked();
        }
        return true;
    }
    return false;
}

/**
 * Answer a call of the properties interface.
 * @param call (const char*)
 * @param in (DBusIter*)
 * @param out (DBusIter*)
 * @return (bool)
 */
static bool props_call(const char* call, DBusIter* in, DBusIter* out) {
    const char* face = bus_get_text(in);
    if (!strcmp(call, "GetAll"))
        return properties_all(face, out);
    const char* name = bus_get_text(in);
    if (!strcmp(call, "Get"))
        return property(face, name, out);
    if (!strcmp(call, "Set") && !strcmp(face, PLAY_PLAYER))
        return player_set(name, in);
    return false;
}

/**
 * Fill a reply for a call on the player object.
 * @param m (DBusMessage*)
 * @return (DBusMessage*) NULL when the call is unknown
 */
static DBusMessage* answer_play(DBusMessage* m) {
    const char *face = g_dbus.message_get_interface(m), *call = g_dbus.message_get_member(m);
    DBusIter in, out;
    DBusMessage* reply = g_dbus.message_new_method_return(m);
    bool ok            = true;
    g_dbus.message_iter_init(m, &in);
    g_dbus.message_iter_init_append(reply, &out);
    if (face && !strcmp(face, "org.freedesktop.DBus.Introspectable") && !strcmp(call, "Introspect"))
        bus_put_text(&out, introspect);
    else if (face && !strcmp(face, PLAY_PROPS))
        ok = props_call(call, &in, &out);
    else if ((!face || !strcmp(face, PLAY_ROOT)) &&
             (!strcmp(call, "Raise") || !strcmp(call, "Quit"))) {
        if (!strcmp(call, "Raise") && app_front())
            plat_window_raise(app_front());
        else if (!strcmp(call, "Quit"))
            plat_quit();
    } else if (!face || !strcmp(face, PLAY_PLAYER))
        ok = player_call(call, &in);
    else if (!strcmp(face, PLAY_LIST))
        ok = tracks_call(call, &in, &out);
    else
        ok = false;
    if (!ok) {
        g_dbus.message_unref(reply);
        return NULL;
    }
    return reply;
}

/**
 * Answer a call, or say that it is unknown.
 * @param m (DBusMessage*)
 * @return (void)
 */
static void answer(DBusMessage* m) {
    const char* path   = g_dbus.message_get_path(m);
    DBusMessage* reply = NULL;
    if (path && !strcmp(path, PLAY_PATH) && g_dbus.message_get_member(m))
        reply = answer_play(m);
    if (!reply)
        reply = g_dbus.message_new_error(m,
                                         path && path[0] && strcmp(path, PLAY_PATH)
                                             ? "org.freedesktop.DBus.Error.UnknownObject"
                                             : "org.freedesktop.DBus.Error.UnknownMethod",
                                         "This object does not do that");
    if (g_play.c && !g_dbus.message_get_no_reply(m))
        g_dbus.connection_send(g_play.c, reply, NULL);
    g_dbus.message_unref(reply);
}

/**
 * Leave the bus.
 * @return (void)
 */
static void drop_bus(void) {
    if (g_play.c) {
        g_dbus.connection_flush(g_play.c);
        g_dbus.connection_close(g_play.c);
        g_dbus.connection_unref(g_play.c);
    }
    g_play.c  = NULL;
    g_play.fd = -1;
}

/**
 * Let what plays be shown by the system from now on.
 * @return (void)
 */
void plat_playing_init(void) {
    DBusError e;
    if (g_play.c || !getenv("DBUS_SESSION_BUS_ADDRESS") || !bus_load())
        return;
    g_dbus.error_init(&e);
    g_play.c = g_dbus.bus_get_private(0, &e);
    g_dbus.error_free(&e);
    if (!g_play.c)
        return;
    g_dbus.connection_set_exit_on_disconnect(g_play.c, 0);
    g_dbus.error_init(&e);
    if (g_dbus.bus_request_name(g_play.c, PLAY_NAME, NAME_NO_QUEUE, &e) != NAME_PRIMARY ||
        !g_dbus.connection_get_unix_fd(g_play.c, &g_play.fd)) {
        g_dbus.error_free(&e);
        drop_bus();
        return;
    }
    g_dbus.error_free(&e);
}

/**
 * Tell those who listen that the track list is as it is now.
 * @return (void)
 */
static void tracks_replaced(void) {
    DBusMessage* m;
    DBusIter it, ids;
    const char* cur = g_play.have ? PLAY_TRACK : PLAY_NONE;
    if (!g_play.c)
        return;
    m = g_dbus.message_new_signal(PLAY_PATH, PLAY_LIST, "TrackListReplaced");
    g_dbus.message_iter_init_append(m, &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "o", &ids);
    put_track_ids(&ids);
    g_dbus.message_iter_close_container(&it, &ids);
    put_basic(&it, T_PATH, &cur);
    g_dbus.connection_send(g_play.c, m, NULL);
    g_dbus.message_unref(m);
}

/**
 * Show what plays, or that nothing does.
 * @param n (const NowPlaying*) NULL: nothing
 * @return (void)
 */
void plat_playing(const NowPlaying* n) {
    if (!g_play.c)
        return;
    g_play.have = n != NULL;
    g_play.at   = now_ms();
    if (n) {
        g_play.n = *n;
        keep_text(g_play.title, sizeof g_play.title, n->title);
        keep_text(g_play.artist, sizeof g_play.artist, n->artist);
        keep_text(g_play.album, sizeof g_play.album, n->album);
        g_play.n.title = g_play.n.artist = g_play.n.album = (Str){0};
    }
    changed(PLAY_PLAYER);
    changed(PLAY_LIST);
    tracks_replaced();
    g_dbus.connection_flush(g_play.c);
}

/**
 * Return the descriptor to wait on.
 * @return (int) -1: none
 */
int playing_fd(void) { return g_play.fd; }

/**
 * Answer what the desktop has asked of the player.
 * @return (void)
 */
void playing_pump(void) {
    DBusMessage* m;
    if (!g_play.c)
        return;
    if (!g_dbus.connection_read_write(g_play.c, 0)) {
        drop_bus();
        return;
    }
    while (g_play.c && (m = g_dbus.connection_pop_message(g_play.c))) {
        if (g_dbus.message_get_type(m) == T_CALL)
            answer(m);
        g_dbus.message_unref(m);
    }
    if (g_play.c)
        g_dbus.connection_flush(g_play.c);
}
#else
/**
 * Return the descriptor to wait on.
 * @return (int) -1
 */
int playing_fd(void) { return -1; }

/**
 * Answer what the desktop has asked of the player.
 * @return (void)
 */
void playing_pump(void) {}
#endif
