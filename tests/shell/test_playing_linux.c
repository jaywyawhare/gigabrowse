#include "../../src/shell/linux_app.h"
#include "../../src/shell/linux_bus.h"
#include "../test.h"
#include "own_bus.h"
#include <stdlib.h>
#include <unistd.h>

#define PLAY_NAME "org.mpris.MediaPlayer2.gigabrowse"
#define PLAY_PATH "/org/mpris/MediaPlayer2"
#define PLAY_ROOT "org.mpris.MediaPlayer2"
#define PLAY_PLAYER "org.mpris.MediaPlayer2.Player"
#define PLAY_LIST "org.mpris.MediaPlayer2.TrackList"
#define PLAY_PROPS "org.freedesktop.DBus.Properties"
#define PLAY_TRACK "/org/mpris/MediaPlayer2/track/1"

/**
 * Wait until the player has answered a call that was sent.
 * @param c (DBusConnection*)
 * @param serial (u32)
 * @return (DBusMessage*) to be freed; NULL when none came
 */
static DBusMessage* wait_reply(DBusConnection* c, u32 serial) {
    for (int i = 0; i < 200; i++) {
        DBusMessage* r;
        playing_pump();
        g_dbus.connection_read_write(c, 10);
        while ((r = g_dbus.connection_pop_message(c))) {
            if (g_dbus.message_get_reply_serial(r) == serial)
                return r;
            g_dbus.message_unref(r);
        }
    }
    return NULL;
}

/**
 * Send a call and wait until the player has answered.
 * @param c (DBusConnection*)
 * @param face (const char*)
 * @param call (const char*)
 * @param a (const char*) first text, or NULL
 * @param b (const char*) second text, or NULL
 * @return (DBusMessage*) to be freed; NULL when none came
 */
static DBusMessage* ask(DBusConnection* c, const char* face, const char* call, const char* a,
                        const char* b) {
    DBusIter it;
    DBusMessage* m = g_dbus.message_new_method_call(PLAY_NAME, PLAY_PATH, face, call);
    u32 serial     = 0;
    g_dbus.message_iter_init_append(m, &it);
    if (a)
        bus_put_text(&it, a);
    if (b)
        bus_put_text(&it, b);
    g_dbus.connection_send(c, m, &serial);
    g_dbus.connection_flush(c);
    g_dbus.message_unref(m);
    return wait_reply(c, serial);
}

/**
 * Read a variant that holds a text.
 * @param m (DBusMessage*)
 * @return (const char*)
 */
static const char* reply_text(DBusMessage* m) {
    DBusIter it;
    if (!m || !g_dbus.message_iter_init(m, &it))
        return "";
    bus_unwrap(&it);
    return bus_get_text(&it);
}

/**
 * Read a variant that holds a number.
 * @param m (DBusMessage*)
 * @return (f64)
 */
static f64 reply_num(DBusMessage* m) {
    DBusIter it;
    f64 v = -1;
    if (!m || !g_dbus.message_iter_init(m, &it) || bus_unwrap(&it) != T_DOUBLE)
        return v;
    g_dbus.message_iter_get_basic(&it, &v);
    return v;
}

/**
 * Read a variant that holds a boolean.
 * @param m (DBusMessage*)
 * @return (int) 1, 0, or -1 when it is none
 */
static int reply_flag(DBusMessage* m) {
    DBusIter it;
    int v = 0;
    if (!m || !g_dbus.message_iter_init(m, &it) || bus_unwrap(&it) != T_BOOL)
        return -1;
    g_dbus.message_iter_get_basic(&it, &v);
    return v != 0;
}

/**
 * Send a call and wait for its reply.
 * @param c (DBusConnection*)
 * @param m (DBusMessage*) freed here
 * @return (DBusMessage*) to be freed; NULL when none came
 */
static DBusMessage* asked(DBusConnection* c, DBusMessage* m) {
    u32 serial = 0;
    g_dbus.connection_send(c, m, &serial);
    g_dbus.connection_flush(c);
    g_dbus.message_unref(m);
    return wait_reply(c, serial);
}

/**
 * Set a property of the player.
 * @param c (DBusConnection*)
 * @param name (const char*)
 * @param sig (const char*) of the value
 * @param type (int)
 * @param v (const void*)
 * @return (DBusMessage*) to be freed; NULL when none came
 */
static DBusMessage* set_prop(DBusConnection* c, const char* name, const char* sig, int type,
                             const void* v) {
    DBusIter it, var;
    DBusMessage* m = g_dbus.message_new_method_call(PLAY_NAME, PLAY_PATH, PLAY_PROPS, "Set");
    g_dbus.message_iter_init_append(m, &it);
    bus_put_text(&it, PLAY_PLAYER);
    bus_put_text(&it, name);
    g_dbus.message_iter_open_container(&it, T_VARIANT, sig, &var);
    g_dbus.message_iter_append_basic(&var, type, v);
    g_dbus.message_iter_close_container(&it, &var);
    return asked(c, m);
}

/**
 * Set a property that holds a number.
 * @param c (DBusConnection*)
 * @param name (const char*)
 * @param v (f64)
 * @return (DBusMessage*) to be freed; NULL when none came
 */
static DBusMessage* set_num(DBusConnection* c, const char* name, f64 v) {
    return set_prop(c, name, "d", T_DOUBLE, &v);
}

/**
 * Set a property that holds a text.
 * @param c (DBusConnection*)
 * @param name (const char*)
 * @param v (const char*)
 * @return (DBusMessage*) to be freed; NULL when none came
 */
static DBusMessage* set_text(DBusConnection* c, const char* name, const char* v) {
    return set_prop(c, name, "s", T_STRING, &v);
}

/**
 * Ask for the metadata of the track that plays.
 * @param c (DBusConnection*)
 * @return (DBusMessage*) to be freed; NULL when none came
 */
static DBusMessage* ask_meta(DBusConnection* c) {
    DBusIter it, ids;
    const char* track = PLAY_TRACK;
    DBusMessage* m =
        g_dbus.message_new_method_call(PLAY_NAME, PLAY_PATH, PLAY_LIST, "GetTracksMetadata");
    g_dbus.message_iter_init_append(m, &it);
    g_dbus.message_iter_open_container(&it, T_ARRAY, "o", &ids);
    g_dbus.message_iter_append_basic(&ids, T_PATH, &track);
    g_dbus.message_iter_close_container(&it, &ids);
    return asked(c, m);
}

/**
 * Return what the tests say is playing.
 * @return (NowPlaying)
 */
static NowPlaying song(void) {
    return (NowPlaying){.title    = S("Song"),
                        .artist   = S("Band"),
                        .album    = S("Record"),
                        .time     = 5,
                        .duration = 60,
                        .rate     = 1,
                        .volume   = 0.5,
                        .playing  = true};
}

/**
 * Check that a missing bus is quiet, and that a private bus can ask the player.
 * @return (void)
 */
static void without_a_desktop(void) {
    NowPlaying n = song();
    unsetenv("DBUS_SESSION_BUS_ADDRESS");
    plat_playing_init();
    CHECK(playing_fd() < 0);
    plat_playing(&n);
    plat_playing(NULL);
    playing_pump();
}

/**
 * Check a reply and free it.
 * @param r (DBusMessage*)
 * @param ok (bool)
 * @return (void)
 */
static void done(DBusMessage* r, bool ok) {
    CHECK(r && ok);
    if (r)
        g_dbus.message_unref(r);
}

/**
 * Ask the extra properties and methods of the player.
 * @param c (DBusConnection*)
 * @return (void)
 */
static void asked_more(DBusConnection* c) {
    DBusMessage* r = ask(c, PLAY_PROPS, "Get", PLAY_PLAYER, "Volume");
    done(r, reply_num(r) == 0.5);
    r = ask(c, PLAY_PROPS, "Get", PLAY_PLAYER, "LoopStatus");
    done(r, !strcmp(reply_text(r), "None"));
    r = ask(c, PLAY_PROPS, "Get", PLAY_PLAYER, "Rate");
    done(r, reply_num(r) == 1);
    r = ask(c, PLAY_PROPS, "Get", PLAY_PLAYER, "Shuffle");
    done(r, r && g_dbus.message_get_type(r) == T_ERROR);
    r = ask(c, PLAY_PROPS, "Get", PLAY_ROOT, "HasTrackList");
    done(r, reply_flag(r) == 1);
    r = set_num(c, "Volume", 0.25);
    done(r, r && g_dbus.message_get_type(r) == T_REPLY);
    r = set_num(c, "Rate", 1.5);
    done(r, r && g_dbus.message_get_type(r) == T_REPLY);
    r = set_text(c, "LoopStatus", "Track");
    done(r, r && g_dbus.message_get_type(r) == T_REPLY);
    r = set_text(c, "LoopStatus", "Playlist");
    done(r, r && g_dbus.message_get_type(r) == T_ERROR);
    r = ask(c, PLAY_PROPS, "Get", PLAY_LIST, "CanEditTracks");
    done(r, reply_flag(r) == 0);
    r = ask_meta(c);
    done(r, r && g_dbus.message_get_type(r) == T_REPLY);
    r = ask(c, PLAY_LIST, "AddTrack", "https://example.test/a.mp3", PLAY_TRACK);
    done(r, r && g_dbus.message_get_type(r) == T_ERROR);
    r = ask(c, "org.freedesktop.DBus.Introspectable", "Introspect", NULL, NULL);
    done(r, r && strstr(reply_text(r), "LoopStatus") && strstr(reply_text(r), "Volume") &&
                strstr(reply_text(r), "TrackList") && !strstr(reply_text(r), "Shuffle"));
}

/**
 * Ask a player that sits on a private bus.
 * @return (void)
 */
static void on_a_bus(void) {
    OwnBus own;
    DBusError e;
    DBusConnection* c;
    DBusMessage* r;
    NowPlaying n = song();
    bool up      = own_bus_start(&own);
    if (!up || !bus_load()) {
        fprintf(stderr, "no dbus-daemon or no libdbus: MPRIS was not tested\n");
        if (up)
            own_bus_end(&own);
        return;
    }
    plat_playing_init();
    CHECK(playing_fd() >= 0);
    plat_playing(&n);
    g_dbus.error_init(&e);
    c = g_dbus.bus_get_private(0, &e);
    g_dbus.error_free(&e);
    CHECK(c != NULL);
    if (c) {
        g_dbus.connection_set_exit_on_disconnect(c, 0);
        r = ask(c, PLAY_PROPS, "Get", PLAY_PLAYER, "PlaybackStatus");
        CHECK(r && g_dbus.message_get_type(r) == T_REPLY);
        CHECK(!strcmp(reply_text(r), "Playing"));
        if (r)
            g_dbus.message_unref(r);
        r = ask(c, PLAY_PLAYER, "PlayPause", NULL, NULL);
        CHECK(r && g_dbus.message_get_type(r) == T_REPLY);
        if (r)
            g_dbus.message_unref(r);
        r = ask(c, PLAY_PLAYER, "Next", NULL, NULL);
        CHECK(r && g_dbus.message_get_type(r) == T_REPLY);
        if (r)
            g_dbus.message_unref(r);
        r = ask(c, PLAY_PLAYER, "OpenUri", "https://example.test/a.mp3", NULL);
        CHECK(r && g_dbus.message_get_type(r) == T_ERROR);
        if (r)
            g_dbus.message_unref(r);
        asked_more(c);
        plat_playing(NULL);
        r = ask(c, PLAY_PROPS, "Get", PLAY_PLAYER, "PlaybackStatus");
        CHECK(!strcmp(reply_text(r), "Stopped"));
        if (r)
            g_dbus.message_unref(r);
        g_dbus.connection_close(c);
        g_dbus.connection_unref(c);
    }
    own_bus_end(&own);
}

/**
 * Run all tests.
 * @return (int) the exit status
 */
int main(void) {
    without_a_desktop();
    on_a_bus();
    TEST_DONE();
}
