#include "../../src/shell/linux_app.h"
#include "../../src/shell/linux_bus.h"
#include "../test.h"
#include "own_bus.h"
#include <stdlib.h>
#include <unistd.h>

#define PLAY_NAME "org.mpris.MediaPlayer2.gigabrowse"
#define PLAY_PATH "/org/mpris/MediaPlayer2"
#define PLAY_PLAYER "org.mpris.MediaPlayer2.Player"
#define PLAY_PROPS "org.freedesktop.DBus.Properties"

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
 * Check that a missing bus is quiet, and that a private bus can ask the player.
 * @return (void)
 */
static void without_a_desktop(void) {
    NowPlaying n = {.title    = S("Song"),
                    .artist   = S("Band"),
                    .album    = S("Record"),
                    .time     = 5,
                    .duration = 60,
                    .rate     = 1,
                    .playing  = true};
    unsetenv("DBUS_SESSION_BUS_ADDRESS");
    plat_playing_init();
    CHECK(playing_fd() < 0);
    plat_playing(&n);
    plat_playing(NULL);
    playing_pump();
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
    NowPlaying n = {.title    = S("Song"),
                    .artist   = S("Band"),
                    .album    = S("Record"),
                    .time     = 5,
                    .duration = 60,
                    .rate     = 1,
                    .playing  = true};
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
        r = ask(c, PLAY_PLAYER, "OpenUri", NULL, NULL);
        CHECK(r && g_dbus.message_get_type(r) == T_ERROR);
        if (r)
            g_dbus.message_unref(r);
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
