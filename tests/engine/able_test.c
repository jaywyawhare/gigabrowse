#include "engine.h"
#include "livemedia.h"
#include "media.h"
#include "os.h"
#include "../sandbox/children.h"
#include "../test.h"
#include "server.h"

#if defined(__APPLE__) || defined(__linux__)
#define SANDBOXES true
#else
#define SANDBOXES false
#endif

static const Route routes[] = {{"/", "text/html", "<p>", 0, 0, NULL, 0}, {.path = NULL}};

static const PageHost host;

/**
 * MediaPlatform.picture_encoder of a system whose encoders are never started here.
 * @param want (const MediaEncode*)
 * @param out (void (*)(void* ud, const MediaPacket* p))
 * @param ud (void*)
 * @return (void*)
 */
static void* no_pictures(const MediaEncode* want, void (*out)(void* ud, const MediaPacket* p),
                         void* ud) {
    UNUSED(want);
    UNUSED(out);
    UNUSED(ud);
    return NULL;
}

/**
 * MediaPlatform.sound_encoder of the same system.
 * @param want (const MediaEncode*)
 * @return (void*)
 */
static void* no_sound(const MediaEncode* want) {
    UNUSED(want);
    return NULL;
}

/**
 * MediaPlatform.encodes of a system without an encoder of AAC.
 * @param c (MediaCodec)
 * @return (bool)
 */
static bool but_aac(MediaCodec c) { return c != CODEC_AAC; }

/**
 * Check what a new page is told of the codecs, in this process or in one of its own.
 * @param apart (bool) the page has a process of its own
 * @param script (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void told(bool apart, const char* script, const char* want) {
    char url[64];
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    browser_use_processes(b, apart);
    Page* p = page_new(b, &host, 400, 300, 1);
    snprintf(url, sizeof url, "http://localhost:%d/", srv_port);
    page_navigate(p, str_c(url));
    Buf got = {0};
    for (const f64 end = now_ms() + 15000; now_ms() < end && !str_eq(buf_str(&got), S("p"));) {
        page_step(p, 5);
        os_sleep(1);
        got.n = 0;
        page_eval(p, S("document.querySelector('p')?.localName"), &got);
    }
    CHECK(page_is_far(p) == apart);
    got.n = 0;
    page_eval(p, str_c(script), &got);
    CHECK_STR(buf_str(&got), str_c(want));
    buf_free(&got);
    page_free(p);
    browser_free(b);
}

#define RECORDED                                                                                   \
    "['video/webm', 'video/mp4', 'audio/webm', 'audio/mp4', 'video/mp4;codecs=avc1', "             \
    "'video/mp4;codecs=\"avc1,mp4a\"'].map(t => +MediaRecorder.isTypeSupported(t)).join('')"

/**
 * Run all of it.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const MediaPlatform part = {
        .picture_encoder = no_pictures, .sound_encoder = no_sound, .encodes = but_aac};
    srv_start(routes);
    media_set_platform(&part);
    if (SANDBOXES)
        use_program(argv[0], "browser-child");
    for (int apart = 0; apart <= SANDBOXES; apart++) {
        told(apart, RECORDED, "101010");
        told(apart,
             "const r = new MediaRecorder(new MediaStream()); let e = ''; try { new "
             "MediaRecorder(new MediaStream(), {mimeType: 'audio/mp4'}) } catch (x) { e = x.name } "
             "e",
             "NotSupportedError");
    }
    static const MediaPlatform decodes = {.encodes = but_aac};
    media_set_platform(&decodes);
    if (SANDBOXES)
        told(true,
             "typeof MediaRecorder + ' ' + new RTCPeerConnection().createDataChannel('d').label",
             "undefined d");
    media_absent = true;
    for (int apart = 0; apart <= SANDBOXES; apart++) {
        told(apart, "document.createElement('video').canPlayType('video/webm') || 'no'", "no");
        told(apart,
             "typeof MediaRecorder + typeof RTCPeerConnection + ('MediaRecorder' in window) + "
             "Object.getOwnPropertyNames(window).includes('RTCPeerConnection') + "
             "typeof RTCSessionDescription",
             "undefinedundefinedfalsefalsefunction");
    }
    sandbox_cool();
    TEST_DONE();
}
