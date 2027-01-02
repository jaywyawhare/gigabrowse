#include "../../src/shell/linux_app.h"
#include "../../src/shell/linux_bus.h"
#include "../../src/shell/permit.h"
#include "../test.h"
#include "livemedia.h"
#include "own_bus.h"
#include <math.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct Fake {
    bool up, click;
    int notes, closes, replaces;
    u32 id;
    char title[80], body[80];
} Fake;

static Fake* fake;
static _Atomic int g_frames, g_sounds;

/**
 * LiveListener.picture: count a picture.
 * @param ud (void*)
 * @param f (MediaFrame*)
 * @return (void)
 */
static void on_picture(void* ud, MediaFrame* f) {
    UNUSED(ud);
    UNUSED(f);
    g_frames++;
}

/**
 * LiveListener.sound: count a block of sound.
 * @param ud (void*)
 * @param pcm (const f32*)
 * @param n (int)
 * @param channels (int)
 * @return (void)
 */
static void on_sound(void* ud, const f32* pcm, int n, int channels) {
    UNUSED(ud);
    UNUSED(pcm);
    UNUSED(n);
    UNUSED(channels);
    g_sounds++;
}

/**
 * Answer GetCapabilities.
 * @param out (DBusIter*)
 * @return (void)
 */
static void put_caps(DBusIter* out) {
    DBusIter list;
    g_dbus.message_iter_open_container(out, T_ARRAY, "s", &list);
    bus_put_text(&list, "body");
    bus_put_text(&list, "actions");
    bus_put_text(&list, "body-markup");
    g_dbus.message_iter_close_container(out, &list);
}

/**
 * Keep what Notify asked to show.
 * @param it (DBusIter*)
 * @return (void)
 */
static void keep_note(DBusIter* it) {
    bus_get_text(it);
    if (g_dbus.message_iter_get_arg_type(it) == T_U32)
        g_dbus.message_iter_get_basic(it, &fake->replaces);
    g_dbus.message_iter_next(it);
    bus_get_text(it);
    snprintf(fake->title, sizeof fake->title, "%s", bus_get_text(it));
    snprintf(fake->body, sizeof fake->body, "%s", bus_get_text(it));
    fake->notes++;
}

/**
 * Serve the notifications daemon.
 * @param c (DBusConnection*)
 * @param m (DBusMessage*)
 * @return (void)
 */
static void serve(DBusConnection* c, DBusMessage* m) {
    const char* call = g_dbus.message_get_member(m);
    DBusIter it, out;
    DBusMessage* r;
    if (!call)
        return;
    r = g_dbus.message_new_method_return(m);
    g_dbus.message_iter_init_append(r, &out);
    if (!strcmp(call, "GetCapabilities"))
        put_caps(&out);
    else if (!strcmp(call, "GetServerInformation")) {
        bus_put_text(&out, "fake");
        bus_put_text(&out, "test");
        bus_put_text(&out, "1");
        bus_put_text(&out, "1.2");
    } else if (!strcmp(call, "Notify") && g_dbus.message_iter_init(m, &it)) {
        keep_note(&it);
        fake->id = fake->id ? fake->id : 7;
        g_dbus.message_iter_append_basic(&out, T_U32, &fake->id);
    } else if (!strcmp(call, "CloseNotification"))
        fake->closes++;
    g_dbus.connection_send(c, r, NULL);
    g_dbus.connection_flush(c);
    g_dbus.message_unref(r);
}

/**
 * Play the notifications daemon until the parent ends.
 * @return (void)
 */
static void play(void) {
    DBusConnection* c = own_bus_name("org.freedesktop.Notifications");
    fake->up          = true;
    for (;;) {
        DBusMessage* m;
        g_dbus.connection_read_write(c, 50);
        while ((m = g_dbus.connection_pop_message(c))) {
            if (g_dbus.message_get_type(m) == T_CALL)
                serve(c, m);
            g_dbus.message_unref(m);
        }
        if (fake->click) {
            DBusIter it;
            DBusMessage* s = g_dbus.message_new_signal(
                "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "ActionInvoked");
            u32 id = fake->id;
            g_dbus.message_iter_init_append(s, &it);
            g_dbus.message_iter_append_basic(&it, T_U32, &id);
            bus_put_text(&it, "default");
            g_dbus.connection_send(c, s, NULL);
            g_dbus.connection_flush(c);
            g_dbus.message_unref(s);
            fake->click = false;
        }
    }
}

/**
 * Wait until a notification is shown or fails.
 * @param key (u32)
 * @return (NoticeEvent)
 */
static NoticeEvent wait_note(u32 key) {
    for (int i = 0; i < 100; i++) {
        ServiceNews news;
        portal_pump();
        services_take(&news);
        for (size_t k = 0; k < news.notices.n; k++)
            if (news.notices.p[k].key == key) {
                NoticeEvent e = news.notices.p[k].e;
                vec_free(&news.notices);
                return e;
            }
        vec_free(&news.notices);
        usleep(10000);
    }
    return NOTICE_FAILED;
}

/**
 * Check that missing backends stay refused, and that pretend still replaces the table.
 * @return (void)
 */
static void test_absent(void) {
    WebNotice n = {.title = S("Hello"), .body = S("World")};
    CHECK(!services.notify(1, &n, S("example"), 0));
    CHECK(!services.locate(true));
    services_pretend();
    CHECK(services.notify(2, &n, S("example"), 0));
    CHECK(pretended.shown == 1);
}

/**
 * Check Notify, replaces and ActionInvoked against a daemon of our own.
 * @return (void)
 */
static void test_notes(void) {
    Surface* icon = surface_new(8, 8);
    WebNotice n   = {.title = S("Title"), .body = S("Body"), .icon = icon};
    CHECK(icon != NULL);
    if (icon)
        icon->px[0] = 0xff336699;
    CHECK(services.notify(3, &n, S("maps.example"), 0));
    CHECK(wait_note(3) == NOTICE_SHOWN);
    CHECK(fake->notes == 1);
    CHECK(!strcmp(fake->title, "Title"));
    CHECK(!strcmp(fake->body, "Body"));
    n.title = S("Again");
    n.body  = S("<b>a & b</b>");
    n.icon  = NULL;
    CHECK(services.notify(4, &n, S("maps.example"), 3));
    CHECK(wait_note(4) == NOTICE_SHOWN);
    CHECK(fake->replaces == 7);
    CHECK(!strcmp(fake->body, "&lt;b&gt;a &amp; b&lt;/b&gt;"));
    fake->click = true;
    CHECK(wait_note(4) == NOTICE_CLICKED);
    surface_free(icon);
}

/**
 * Check a missing camera; with GIGABROWSE_CAPTURE set, record from the real devices too.
 * @return (void)
 */
static void test_capture(void) {
    LiveSource* none = live_new(MEDIA_VIDEO, NULL, NULL);
    CaptureWish gone = {.what = PERM_CAMERA, .w = 640, .h = 480, .fps = 30};
    snprintf(gone.device, sizeof gone.device, "/dev/video-none");
    CHECK(services.record(&gone, none) == NULL);
    live_unref(none);
    if (!getenv("GIGABROWSE_CAPTURE"))
        return;
    CaptureDevice all[8];
    int n = services.devices(all, 8), cams = 0, mics = 0;
    for (int i = 0; i < n; i++)
        cams += all[i].camera, mics += !all[i].camera;
    if (cams) {
        CHECK(services.access(PERM_CAMERA, false) == PERM_ALLOW);
        CHECK(services.access(PERM_CAMERA, true) == PERM_ALLOW);
    } else
        CHECK(services.access(PERM_CAMERA, false) != PERM_ALLOW);
    if (mics)
        CHECK(services.access(PERM_MICROPHONE, false) == PERM_ALLOW);
    for (int want = 1; want >= 0; want--)
        for (int i = 0; i < n; i++)
            if (!!all[i].camera == want) {
                LiveSource* src  = live_new(want ? MEDIA_VIDEO : MEDIA_AUDIO, NULL, NULL);
                CaptureWish wish = {
                    .what = want ? PERM_CAMERA : PERM_MICROPHONE, .w = 640, .h = 480, .fps = 30};
                void* rec;
                snprintf(wish.device, sizeof wish.device, "%s", all[i].id);
                live_listen(src, &(LiveListener){.picture = on_picture, .sound = on_sound});
                rec = services.record(&wish, src);
                CHECK(rec != NULL);
                for (int t = 0; rec && t < 80 && !(want ? g_frames : g_sounds); t++)
                    usleep(25000);
                if (rec)
                    CHECK(want ? g_frames > 0 : g_sounds > 0);
                if (rec)
                    services.stop(rec);
                live_unref(src);
                g_frames = g_sounds = 0;
                break;
            }
}

/**
 * Run all tests.
 * @return (int) the exit status
 */
int main(void) {
    OwnBus own;
    const Services refused = services;
    const char* had        = getenv("DBUS_SESSION_BUS_ADDRESS");
    char saved[200]        = "";
    int live_status        = 0;
    if (had)
        snprintf(saved, sizeof saved, "%s", had);
    fake = mmap(NULL, sizeof *fake, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    CHECK(fake != MAP_FAILED);
    if (saved[0]) {
        pid_t live = fork();
        if (!live) {
            WebNotice n = {.title = S("GigaBrowse"), .body = S("Linux services")};
            portal_start();
            services_linux();
            if (!services.notify(9, &n, S("example"), 0)) {
                portal_stop();
                _exit(2);
            }
            if (wait_note(9) != NOTICE_SHOWN) {
                portal_stop();
                _exit(1);
            }
            portal_stop();
            _exit(0);
        }
        CHECK(live > 0);
        CHECK(waitpid(live, &live_status, 0) == live);
        if (!WIFEXITED(live_status) || WEXITSTATUS(live_status) == 1)
            CHECK(false);
        if (WIFEXITED(live_status) && WEXITSTATUS(live_status) == 2)
            fprintf(stderr, "no notification daemon: live Notify was not tested\n");
    }
    if (own_bus_start(&own) && bus_load()) {
        portal_start();
        services_linux();
        test_absent();
        pid_t service = fork();
        if (!service)
            play();
        CHECK(own_bus_waits(&fake->up));
        services_linux();
        test_notes();
        kill(service, SIGKILL);
        waitpid(service, NULL, 0);
        portal_stop();
    } else
        fprintf(stderr, "no dbus-daemon or no libdbus: notifications were not tested\n");
    services = refused;
    services_linux();
    test_capture();
    own_bus_end(&own);
    TEST_DONE();
}
