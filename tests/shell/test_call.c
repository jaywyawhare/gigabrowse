#include "../../src/shell/shell.h"
#include "../rtc_ends.h"
#include "../test.h"
#include "livemedia.h"
#include "rtc.h"
#include <math.h>
#include <pthread.h>
#include <unistd.h>

/**
 * Do what a page would do with the news of an end.
 * @param e (End*)
 * @return (void)
 */
static void pump(End* e) {
    RtcNews n;
    while (rtc_next(e->k, &n)) {
        const Str t = buf_str(&n.text);
        switch (n.what) {
        case RTC_CANDIDATE:
            e->candidates++;
            e->hosts += str_ends(t, S("typ host"));
            e->address_told |= str_find(t, S("127.0.0.1")) >= 0 || str_find(t, S("192.168")) >= 0;
            CHECK(str_find(t, S(".local ")) > 0);
            CHECK(rtc_candidate(e->other->k, t));
            break;
        case RTC_GATHERED:
            e->gathered++;
            rtc_peer_done(e->other->k);
            break;
        case RTC_CHANNELS:
            e->channels += n.flag;
            break;
        case RTC_CHANNEL_NEW:
            e->made++;
            CHECK_STR(str_sub(t, 0, (size_t)n.flag), S("chat"));
            CHECK_STR(str_sub(t, (size_t)n.flag, t.n), S("v1"));
            CHECK(!n.channel.ordered && n.channel.retransmits == 3 && n.id == 0);
            break;
        case RTC_CHANNEL_OPEN:
            e->open++;
            break;
        case RTC_CHANNEL_OVER:
            e->over++;
            break;
        case RTC_MESSAGE:
            e->messages++;
            e->bytes += t.n;
            snprintf(e->last, sizeof e->last, STR_FMT, STR_ARG(str_sub(t, 0, 60)));
            break;
        case RTC_SENT:
            e->sent += n.number;
            break;
        case RTC_ARRIVING:
            e->arriving++;
            break;
        default:
            break;
        }
        buf_free(&n.text);
    }
}

/**
 * Tell whether the channel is open at both ends.
 * @param e (End*)
 * @return (bool)
 */
static bool channel_there(End* e) { return e[0].open && e[1].made; }

/**
 * Tell whether all messages have come, and their sender knows it.
 * @param e (End*)
 * @return (bool)
 */
static bool all_there(End* e) {
    return e[1].messages >= 52 && e[0].messages >= 1 && e[0].sent >= e[1].bytes;
}

/**
 * Tell whether the channel is closed at both ends.
 * @param e (End*)
 * @return (bool)
 */
static bool closed(End* e) { return e[0].over && e[1].over; }

/**
 * Tell whether the other end is gone.
 * @param e (End*)
 * @return (bool)
 */
static bool gone(End* e) { return rtc_dtls_state(e[1].k) == RTC_DTLS_CLOSED; }

/**
 * Make two ends that know of each other what a description would say.
 * @param e (End[2])
 * @param toward (const char*)
 * @param proud (bool) both believe that they decide
 * @return (void)
 */
static void meet(End e[2], const char* toward, bool proud) {
    RtcIdentity* c[2];
    RtcGather g = {0};
    snprintf(g.toward, sizeof g.toward, "%s", toward);
    for (int i = 0; i < 2; i++) {
        c[i]   = rtc_identity_new();
        e[i]   = (End){.other = &e[!i]};
        e[i].k = rtc_new(c[i], nothing, NULL);
    }
    for (int i = 0; i < 2; i++) {
        Buf name = {0}, password = {0}, print = {0};
        rtc_credentials(e[!i].k, &name, &password);
        rtc_identity_print(c[!i], &print);
        rtc_lead(e[i].k, i == 0 || proud);
        rtc_gather(e[i].k, &g);
        rtc_peer(e[i].k, buf_str(&name), buf_str(&password), false);
        rtc_fingerprint(e[i].k, S("sha-256"), buf_str(&print));
        rtc_begin(e[i].k, i == 0);
        buf_free(&name);
        buf_free(&password);
        buf_free(&print);
    }
    rtc_identity_unref(c[0]);
    rtc_identity_unref(c[1]);
}

/**
 * Check messages.
 * @return (void)
 */
static void messages(void) {
    End e[2];
    const f64 from = now_ms();
    meet(e, "localhost", true);
    rtc_messages(e[0].k, 5000);
    rtc_messages(e[1].k, 5000);
    rtc_channel_open(
        e[0].k,
        &(RtcChannel){
            .id = 0, .retransmits = 3, .lifetime = -1, .label = S("chat"), .protocol = S("v1")});
    CHECK(until(e, connected, 10000));
    printf("connected after %.0f ms\n", now_ms() - from);
    CHECK(until(e, channel_there, 3000));
    CHECK(e[0].hosts == 1 && e[1].hosts == 1 && !e[0].address_told && !e[1].address_told);
    Buf big = {0};
    for (int i = 0; i < 200000; i++)
        buf_putc(&big, (char)i);
    for (int i = 0; i < 50; i++)
        rtc_channel_send(e[0].k, 0, buf_str(&big), true);
    rtc_channel_send(e[0].k, 0, S(""), false);
    rtc_channel_send(e[0].k, 0, S("bye"), false);
    rtc_channel_send(e[1].k, 0, S("hello back"), false);
    const f64 begun = now_ms();
    CHECK(until(e, all_there, 10000));
    printf("10 MB in %.0f ms: %d messages, %zu bytes, %zu known to have come\n", now_ms() - begun,
           e[1].messages, e[1].bytes, e[0].sent);
    CHECK(e[1].messages == 52 && e[1].bytes == 50 * 200000 + 3 && e[0].sent == e[1].bytes);
    CHECK_STR(str_c(e[0].last), S("hello back"));
    rtc_channel_close(e[0].k, 0);
    CHECK(until(e, closed, 3000));
    RtcStats s;
    rtc_stats(e[0].k, &s);
    CHECK(s.rtt > 0 && s.rtt < 200 && s.sent > 10000000 && s.via == 0);
    rtc_free(e[0].k);
    e[0] = e[1];
    CHECK(until(e, gone, 5000));
    rtc_free(e[1].k);
    buf_free(&big);
}

typedef struct Seen {
    int pictures, frames;
    u32 middle, left;
    int w, h, crossings;
    f32 last, loud;
} Seen;

/**
 * LiveListener.picture.
 * @param ud (void*) Seen
 * @param f (MediaFrame*)
 * @return (void)
 */
static void on_picture(void* ud, MediaFrame* f) {
    Seen* s   = ud;
    s->w      = f->w;
    s->h      = f->h;
    s->left   = f->s->px[(size_t)(f->s->h / 8) * (size_t)f->s->stride + (size_t)(f->s->w / 16)];
    s->middle = f->s->px[(size_t)(f->s->h / 8) * (size_t)f->s->stride + (size_t)(f->s->w * 9 / 16)];
    s->pictures++;
}

/**
 * LiveListener.sound.
 * @param ud (void*) Seen
 * @param pcm (const f32*)
 * @param n (int)
 * @param channels (int)
 * @return (void)
 */
static void on_sound(void* ud, const f32* pcm, int n, int channels) {
    Seen* s = ud;
    for (int i = 0; i < n; i++) {
        s->crossings += (s->last < 0) != (pcm[i * channels] < 0);
        s->last = pcm[i * channels];
        s->loud = MAX(s->loud, fabsf(s->last));
    }
    s->frames += n;
}

/**
 * Tell whether two colors are about the same: coding changes them a little.
 * @param a (u32)
 * @param b (u32)
 * @return (bool)
 */
static bool near(u32 a, u32 b) {
    int d = 0;
    for (int i = 0; i < 24; i += 8)
        d = MAX(d, abs((int)(a >> i & 255) - (int)(b >> i & 255)));
    return d < 40;
}

/**
 * Check a call with pictures and sound, one of them in both directions.
 * @return (void)
 */
static void call(void) {
    End e[2];
    Seen film = {0}, tone = {0}, back = {0};
    LiveSource *camera = live_new(MEDIA_VIDEO, NULL, NULL),
               *mic    = live_new(MEDIA_AUDIO, NULL, NULL);
    void* a            = services.record(
        &(CaptureWish){.what = PERM_CAMERA, .device = "test-camera", .w = 1280, .h = 720}, camera);
    void* b = services.record(&(CaptureWish){.what = PERM_MICROPHONE}, mic);
    meet(e, "127.0.0.1", false);
    for (int i = 0; i < 2; i++) {
        RtcMedia m = {.kind     = MEDIA_VIDEO,
                      .mid      = "0",
                      .send     = i == 0,
                      .receive  = i == 1,
                      .payload  = 102,
                      .accept   = {102},
                      .naccept  = 1,
                      .ssrc     = 1000 + (u32)i,
                      .ext_wide = 3,
                      .ext_mid  = 4};
        rtc_media(e[i].k, 0, &m);
        m.kind = MEDIA_AUDIO;
        m.send = m.receive = true;
        m.payload = m.accept[0] = 111;
        m.ssrc += 50;
        strcpy(m.mid, "1");
        rtc_media(e[i].k, 1, &m);
        rtc_media_source(e[i].k, 1, mic);
    }
    rtc_media_source(e[0].k, 0, camera);
    LiveSource* in       = rtc_media_sink(e[1].k, 0, MEDIA_VIDEO);
    LiveSource* heard[2] = {rtc_media_sink(e[0].k, 1, MEDIA_AUDIO),
                            rtc_media_sink(e[1].k, 1, MEDIA_AUDIO)};
    live_listen(in, &(LiveListener){&film, on_picture, NULL, NULL});
    live_listen(heard[0], &(LiveListener){&back, NULL, on_sound, NULL});
    live_listen(heard[1], &(LiveListener){&tone, NULL, on_sound, NULL});
    CHECK(until(e, connected, 10000));
    until(e, NULL, 3000);
    const Seen before = tone;
    until(e, NULL, 5000);
    RtcMediaStats out, got;
    RtcStats s;
    rtc_stats(e[0].k, &s);
    rtc_media_stats(e[0].k, 0, &out);
    rtc_media_stats(e[1].k, 0, &got);
    const f64 hz =
        (tone.crossings - before.crossings) / 2. / ((f64)(tone.frames - before.frames) / LIVE_RATE);
    printf("film: %d pictures, last %dx%d, sent %dx%d at %d kbit/s of %.0f, %u keys, %d lost; "
           "tone: %d frames, %.0f Hz, %.2f loud; rtt %.1f ms\n",
           film.pictures, film.w, film.h, out.w, out.h, out.bits / 1000, s.rate / 1000, out.keys,
           got.lost, tone.frames, hz, (f64)tone.loud, s.rtt);
    const bool seen = media_encodes(CODEC_H264) && media_can(CODEC_H264);
    if (seen) {
        CHECK(film.pictures > 180 && near(film.left, 0xffe8e8e8) && near(film.middle, 0xffc45bb8));
        CHECK(film.w == 1280 && film.h == 720);
    }
    CHECK(got.lost == 0 && got.frames_got == (u32)film.pictures);
    CHECK(fabs(hz - 440) < 12 && tone.loud > .2f && tone.loud < .5f);
    CHECK(tone.frames - before.frames > LIVE_RATE * 4.8 &&
          tone.frames - before.frames < LIVE_RATE * 5.3);
    CHECK(back.frames > LIVE_RATE * 6);
    CHECK(e[1].arriving == 1 + seen && e[0].arriving == 1);
    rtc_free(e[1].k);
    rtc_free(e[0].k);
    services.stop(a);
    services.stop(b);
    live_unref(camera);
    live_unref(mic);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    plat_media_init();
    media_set_silent(true);
    services_pretend();
    messages();
    call();
    TEST_DONE();
}
