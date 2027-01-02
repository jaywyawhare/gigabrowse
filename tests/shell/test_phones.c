#include "../../src/shell/layers.h"
#include "../../src/shell/phones.h"
#include "../../src/shell/pages_priv.h"
#include "../../src/shell/vault.h"
#include "ext_app.h"
#include "../fake_phone.h"
#include "sandbox.h"

#define ID_A "aaaaaaaabbbbccccddddeeeeeeeeeeee"
#define ID_B "11111111-2222-3333-4444-555555555555"

static int looks;
static u8 router_mac = 1;
static u16 calls_port;

/**
 * Stand in for os_near: this computer is alone in its network.
 * @param out (OsNear*)
 * @return (bool)
 */
static bool near_here(OsNear* out) {
    looks++;
    *out = (OsNear){.me     = {.ip = {127, 0, 0, 1}},
                    .all    = {.ip = {127, 0, 0, 1}, .port = calls_port},
                    .router = {.ip = {127, 0, 0, 2}},
                    .mac    = {2, 0, 0, 0, 0, router_mac},
                    .bits   = 8};
    return router_mac != 0;
}

/**
 * Let the browser run for a moment.
 * @return (void)
 */
static void turn(void) {
    app_pump(1);
    os_sleep(1);
}

/**
 * Wait until something is so.
 * @param is (bool (*)(void))
 * @return (bool)
 */
static bool until(bool (*is)(void)) {
    for (const f64 end = now_ms() + 20000; now_ms() < end;) {
        if (is())
            return true;
        turn();
    }
    turn();
    return is();
}

/**
 * Return how it stands.
 * @return (PhoneState)
 */
static PhoneState state(void) {
    PhoneState s;
    phones_state(&s);
    return s;
}

/**
 * Tell whether the browser listens.
 * @return (bool)
 */
static bool listens(void) { return state().port != 0; }

/**
 * Tell whether it does not.
 * @return (bool)
 */
static bool silent(void) { return state().port == 0; }

/**
 * Tell whether it knows in which network it is.
 * @return (bool)
 */
static bool placed(void) { return *state().net != 0; }

/**
 * Tell whether the first phone is here.
 * @return (bool)
 */
static bool here(void) { return phones_at(0) && phones_at(0)->conn; }

/**
 * Tell whether the first phone is away.
 * @return (bool)
 */
static bool away(void) { return !here(); }

/**
 * Tell whether somebody could be paired.
 * @return (bool)
 */
static bool guest(void) { return phones_guest(0) != NULL; }

/**
 * Tell whether nobody could.
 * @return (bool)
 */
static bool no_guest(void) { return !guest(); }

/**
 * Tell whether a question is open.
 * @return (bool)
 */
static bool asked(void) { return guest() && phones_guest(0)->ask; }

/**
 * Tell whether none is.
 * @return (bool)
 */
static bool not_asked(void) { return !asked(); }

/**
 * Tell whether something was sent.
 * @return (bool)
 */
static bool sent(void) { return phones_item(0) != NULL; }

/**
 * Press a button of about:phone.
 * @param act (const char*)
 * @return (void)
 */
static void push(const char* act) {
    char js[120];
    snprintf(js, sizeof js, "document.querySelector('[data-do=%s]').click(),1", act);
    EVAL(js, "1");
    rest(30);
}

/**
 * With PICTURES=folder in the environment: draw the window, light and dark, into files.
 * @param name (const char*)
 * @return (void)
 */
static void picture(const char* name) {
    static const int sizes[][2] = {{1280, 800}, {800, 600}};
    const char* dir             = getenv("PICTURES");
    Win* w                      = app.wins.p[0];
    for (int i = 0; dir && i < 2; i++) {
        char path[700];
        Buf b    = {0};
        Layers k = {0};
        Rect damage;
        Surface* s = surface_new(sizes[i][0], sizes[i][1]);
        app_set_dark(i == 1);
        win_resize(w, (f32)sizes[i][0], (f32)sizes[i][1], 1);
        rest(400);
        snprintf(path, sizeof path, "%s/%s-%d.png", dir, name, sizes[i][0]);
        win_dirty(w, DIRTY_UI | DIRTY_PAGES);
        layers_draw(w, &k, &damage);
        layers_compose(w, &k, s, (Rect){0, 0, w->w, w->h});
        CHECK(png_encode(s, &b) && file_write(path, buf_str(&b)));
        layers_free(&k);
        surface_free(s);
        buf_free(&b);
    }
    if (dir) {
        app_set_dark(false);
        win_resize(w, 1200, 800, 1);
        rest(100);
    }
}

/**
 * Connect a stand-in to the browser.
 * @return (int) a socket, or -1
 */
static int dial(void) {
    const OsAddr a = {.ip = {127, 0, 0, 1}, .port = state().port};
    int error      = 0;
    const int s    = a.port ? os_connect(&a, &error) : -1;
    return s >= 0 && os_sock_wait(s, true, 2000) ? s : -1;
}

/**
 * Let a phone connect and prove who it is.
 * @param f (FakePhone*)
 * @return (bool) false: it was sent away
 */
static bool comes(FakePhone* f) {
    fake_hang_up(f);
    const int s = dial();
    return s >= 0 && fake_dialled(f, s, "");
}

/**
 * Wait until the browser has ended the connection of a phone.
 * @param f (FakePhone*)
 * @return (bool)
 */
static bool sent_away(FakePhone* f) {
    Buf line = {0};
    int r    = 1;
    while (r > 0) {
        line.n = 0;
        r      = fake_line(f, 3000, &line);
    }
    buf_free(&line);
    return r < 0;
}

/**
 * Wait for a packet with a text in it.
 * @param f (FakePhone*)
 * @param part (Str)
 * @return (bool)
 */
static bool hears(FakePhone* f, Str part) {
    Buf line = {0};
    bool ok  = false;
    while (!ok && (line.n = 0, fake_line(f, 20000, &line)) == 1)
        ok = str_find(buf_str(&line), part) >= 0;
    buf_free(&line);
    return ok;
}

/**
 * Off, and on in a network that is not the user's: nothing listens, nothing is said.
 * @param f (FakePhone*)
 * @return (void)
 */
static void quiet(FakePhone* f) {
    const OsAddr a = {.ip = {127, 0, 0, 1}, .port = calls_port};
    const int s    = os_open_udp(&a);
    char b[2000];
    OsAddr from;
    rest(300);
    CHECK(!looks && !secret_stand_in.phones.n && !app.prof.set.phones);
    win_command(app.wins.p[0], CMD_PHONE);
    rest(50);
    EVAL("document.querySelector('h1').textContent", "Connect a Phone");
    EVAL("document.querySelector('.called').value", "My Computer");
    CHECK(!looks);
    picture("off");
    EVAL("document.querySelector('.called').value = 'De<s>k', 1", "1");
    push("on");
    CHECK(until(placed) && looks > 0);
    CHECK(state().on && !state().own && !state().port && app.prof.set.phones);
    CHECK_STR(str_c(state().name), S("Desk"));
    CHECK(dial() < 0);
    CHECK(os_recv_from(s, b, sizeof b, &from) < 0);
    EVAL("document.querySelectorAll('[data-do=seek]').length", "0");
    push("mine");
    CHECK(until(listens) && state().own);
    rest(50);
    const ptrdiff_t n = os_recv_from(s, b, sizeof b, &from);
    CHECK(n > 0 && str_find(str_n(b, (size_t)MAX(n, 0)), S("\"deviceName\":\"Desk\"")) >= 0);
    CHECK(from.ip[0] == 127);
    os_sock_close(s);
    CHECK(!comes(f) && !guest());
    fake_hang_up(f);
}

/**
 * Wait for our question, and check that both sides compute the same from its time.
 * @param f (FakePhone*)
 * @return (void)
 */
static void hears_question(FakePhone* f) {
    Buf line = {0};
    char key[9];
    i32 at = -1;
    while (at < 0 && (line.n = 0, fake_line(f, 3000, &line)) == 1)
        at = (i32)str_find(buf_str(&line), S("\"timestamp\":"));
    buf_putc(&line, 0);
    CHECK(at >= 0);
    const u64 time = at < 0 ? 0 : strtoull(line.p + at + 12, NULL, 10);
    CHECK(fabs((f64)time - wall_ms() / 1000) < 610);
    fake_key(f, time, key);
    CHECK_STR(str_c(asked() ? phones_guest(0)->key : ""), str_c(key));
    EVAL("document.querySelector('.same').textContent", key);
    buf_free(&line);
}

/**
 * The phone asks in vain, then this side asks and both say yes.
 * @param f (FakePhone*)
 * @return (void)
 */
static void phone_asks(FakePhone* f) {
    char body[80];
    const u64 now = (u64)(wall_ms() / 1000);
    push("seek");
    CHECK(comes(f) && until(guest));
    EVAL("document.querySelectorAll('[data-do=pair]').length", "1");
    EVAL("document.body.textContent.includes('Only the weaker way')", "true");
    CHECK(fake_send(f, "share.request", "{\"url\":\"https://a.example/\"}"));
    CHECK(fake_send(f, "pair", "{\"pair\":true}"));
    CHECK(fake_send(f, "pair", "{\"pair\":true,\"timestamp\":1000}"));
    CHECK(hears(f, S("\"pair\":false")) && !asked() && !sent());
    EVAL("document.querySelector('.bad').textContent.includes('choose Connect')", "true");
    snprintf(body, sizeof body, "{\"pair\":true,\"timestamp\":%llu}", (unsigned long long)now);
    CHECK(fake_send(f, "pair", body) && hears(f, S("\"pair\":false")) && !asked());
    CHECK(!phones_at(0));
    push("pair");
    hears_question(f);
    CHECK(fake_send(f, "pair", "{\"pair\":true}"));
    rest(50);
    CHECK(!phones_at(0));
    picture("compare");
    push("same");
    CHECK(until(here) && no_guest() && !state().seeking);
    CHECK_STR(str_c(phones_at(0)->name), S("Pixel"));
    EVAL("document.querySelectorAll('[data-do=ask]').length", "1");
}

/**
 * What the phone sends is offered, and does nothing by itself.
 * @param f (FakePhone*)
 * @return (void)
 */
static void phone_sends(FakePhone* f) {
    Win* w         = app.wins.p[0];
    const size_t n = w->tabs.n;
    char url[200], body[260];
    snprintf(url, sizeof url, "http://localhost:%d/none", srv_port);
    snprintf(body, sizeof body, "{\"url\":\"%s?utm_source=phone\"}", url);
    CHECK(fake_send(f, "share.request", body) && until(sent));
    rest(50);
    CHECK(w->tabs.n == n && w->toast.undo == TOAST_CALL && !strcmp(w->toast.act, "Open"));
    CHECK(str_find(str_c(w->toast.text), S("localhost")) >= 0);
    w->toast.call(w);
    rest(200);
    CHECK(w->tabs.n == n + 1 && !sent());
    CHECK_STR(str_c(front()->url), str_c(url));
    CHECK(fake_send(f, "share.request", "{\"filename\":\"x.exe\"}"));
    rest(100);
    CHECK(!sent() && str_find(str_c(w->toast.text), S("Files are not accepted")) >= 0);
    CHECK(fake_send(f, "clipboard", "{\"content\":\"some words\"}") && until(sent));
    CHECK(!strcmp(w->toast.act, "Copy") && phones_item(0)->kind == GIFT_CLIP);
    win_command(w, CMD_PHONE);
    rest(50);
    picture("sent");
    phones_item_done(phones_item(0)->id);
    CHECK(!sent());
}

/**
 * A code out of a notification is offered in the field for it.
 * @param f (FakePhone*)
 * @return (void)
 */
static void code_comes(FakePhone* f) {
    Win* w   = app.wins.p[0];
    Buf name = {0};
    visit("localhost", "/code");
    EVAL("c.focus(), 1", "1");
    rest(50);
    CHECK(login_mode(w) == LOGIN_OFF);
    CHECK(
        fake_send(f, "notification",
                  "{\"id\":\"1\",\"appName\":\"Messages\",\"title\":\"Acme Bank\",\"text\":\"Your "
                  "code is 482913. Do not share it.\"}"));
    CHECK(until(sent));
    CHECK(!*phones_item(0)->text);
    rest(100);
    EVAL("c.value", "");
    if (login_mode(w) != LOGIN_PICK)
        login_seek(w);
    rest(500);
    CHECK(login_mode(w) == LOGIN_PICK && !rect_empty(login_rect(w, LC_PHONE)));
    login_name(w, LC_PHONE, &name);
    CHECK_STR(buf_str(&name), S("Fill the code from Acme Bank, \xE2\x80\x9CPixel\xE2\x80\x9D"));
    picture("code");
    if (login_mode(w) != LOGIN_PICK)
        login_seek(w);
    rest(500);
    login_press(w, LC_PHONE);
    EVAL("c.value", "482913");
    CHECK(!sent());
    CHECK(fake_send(f, "notification",
                    "{\"title\":\"Shop\",\"text\":\"Your code is 771204.\\n\\n@shop.example "
                    "#771204\"}") &&
          until(sent));
    CHECK(!phones_code(S("http://localhost:1"), S("http://localhost:1/code")));
    CHECK(phones_code(S("https://shop.example"), S("https://shop.example/code")) != NULL);
    time_shift(3 * 6e4, 3 * 6e4);
    rest(50);
    CHECK(!sent());
    buf_free(&name);
}

/**
 * The page in front goes to the phone; none does from a private window.
 * @param f (FakePhone*)
 * @return (void)
 */
static void page_goes(FakePhone* f) {
    Win* w = app.wins.p[0];
    bool on;
    CHECK(win_command_enabled(w, CMD_PHONE_SEND, &on));
    win_command(w, CMD_PHONE_SEND);
    CHECK(hears(f, S("/code\"")));
    win_command(w, CMD_PHONE);
    rest(50);
    CHECK(!win_command_enabled(w, CMD_PHONE_SEND, &on));
}

/**
 * Say where a phone listens, and take the connection that the browser makes.
 * @param f (const FakePhone*)
 * @return (int) a socket, or -1
 */
static int called(const FakePhone* f) {
    OsAddr at = {.ip = {127, 0, 0, 1}}, to = {.ip = {127, 0, 0, 1}, .port = pdoor_udp};
    Buf b          = {0};
    const int door = os_listen(&at), s = os_open_udp(&(OsAddr){.ip = {127, 0, 0, 1}});
    os_sock_no_wait(door);
    fake_identity(f, NULL, at.port, &b);
    CHECK(os_send_to(s, b.p, b.n, &to) == (ptrdiff_t)b.n);
    int got = -1;
    for (const f64 end = now_ms() + 3000; got < 0 && now_ms() < end; turn())
        got = os_accept(door);
    os_sock_no_wait(got);
    os_sock_close(door);
    os_sock_close(s);
    buf_free(&b);
    return got;
}

/**
 * Another phone with the id of the first one, and the first one again when it calls.
 * @param f (FakePhone*)
 * @return (void)
 */
static void comes_back(FakePhone* f) {
    FakePhone other;
    const u32 was = phones_at(0)->conn;
    fake_new(&other, ID_A, "Pixel", false, turn);
    comes(&other);
    CHECK(sent_away(&other) && phones_at(0)->conn == was);
    fake_free(&other);
    fake_hang_up(f);
    CHECK(until(away));
    const int got = called(f);
    CHECK(got >= 0 && fake_answered(f, got) && until(here));
    CHECK(fake_send(f, "share.request", "{\"text\":\"again\"}") && until(sent));
    phones_item_done(phones_item(0)->id);
    CHECK(fake_send(f, "share.request", "{\"text\":\"and gone\"}"));
    fake_hang_up(f);
    CHECK(until(sent) && until(away));
    phones_item_done(phones_item(0)->id);
    CHECK(comes(f) && until(here));
}

/**
 * This side asks, and gets a no, no answer and a yes.
 * @param f (FakePhone*)
 * @return (void)
 */
static void we_ask(FakePhone* f) {
    char key[9];
    phones_seek(true);
    CHECK(comes(f) && until(guest));
    rest(30);
    push("pair");
    CHECK(asked() && hears(f, S("\"timestamp\":")));
    push("differ");
    CHECK(!asked() && no_guest() && hears(f, S("\"pair\":false")) && sent_away(f));
    CHECK(state().seeking && !comes(f) && !guest() && here());
    phones_seek(false);
    phones_seek(true);
    CHECK(comes(f) && until(guest));
    rest(30);
    push("pair");
    CHECK(asked() && fake_send(f, "pair", "{\"pair\":false}") && until(not_asked));
    phones_ask_ms = 150;
    push("pair");
    CHECK(until(not_asked) && hears(f, S("\"pair\":false")) && guest());
    phones_ask_ms = 30000;
    push("pair");
    snprintf(key, sizeof key, "%s", asked() ? phones_guest(0)->key : "");
    CHECK(strlen(key) == 8);
    CHECK(fake_send(f, "pair", "{\"pair\":true}"));
    rest(100);
    CHECK(!phones_at(1) && asked());
    push("same");
    CHECK(phones_at(1) && phones_at(1)->conn && !strcmp(phones_at(1)->id, ID_B));
    CHECK(fake_send(f, "clipboard", "{\"content\":\"x\"}") && until(sent));
    phones_item_done(phones_item(0)->id);
}

/**
 * Look for devices anew, and let one come.
 * @param f (FakePhone*)
 * @return (void)
 */
static void search(FakePhone* f) {
    phones_seek(false);
    phones_seek(true);
    CHECK(comes(f) && until(guest));
    rest(30);
}

/**
 * Forget the pairing with a device.
 * @param f (FakePhone*)
 * @return (void)
 */
static void unpair(FakePhone* f) {
    phones_drop(f->id);
    CHECK(sent_away(f) && !phones_at(0));
}

/**
 * Tell whether characters are on show.
 * @return (bool)
 */
static bool shown(void) { return asked() && *phones_guest(0)->key; }

/**
 * Ask as our own browser, up to the characters.
 * @param f (FakePhone*)
 * @param lie (bool) reveal another nonce than the one of the commitment
 * @return (bool) the characters are on show, and the same on both sides
 */
static bool device_asks(FakePhone* f, bool lie) {
    u8 nonce[32], commit[32], other[32];
    char key[9];
    os_random(nonce, sizeof nonce);
    fake_commit(f, nonce, commit);
    if (!fake_step(f, 1, commit) || !fake_hears_step(f, 2, other))
        return false;
    rest(30);
    CHECK(asked() && !shown());
    EVAL("document.querySelectorAll('.same').length", "0");
    nonce[0] ^= lie;
    if (!fake_step(f, 3, nonce) || !until(lie ? no_guest : shown))
        return false;
    fake_shown(f, true, nonce, other, key);
    return !lie && !strcmp(key, phones_guest(0)->key);
}

/**
 * Two of our own browsers, whichever begins.
 * @param f (FakePhone*)
 * @return (void)
 */
static void our_own(FakePhone* f) {
    u8 nonce[32], other[32], commit[32], want[32];
    char key[9];
    search(f);
    EVAL("document.body.textContent.includes('GigaBrowse, not connected yet')", "true");
    CHECK(device_asks(f, false));
    rest(30);
    EVAL("document.querySelector('.same').textContent.length", "7");
    EVAL("document.body.textContent.includes('weaker way')", "false");
    picture("ours");
    CHECK(fake_step(f, 4, NULL));
    rest(100);
    CHECK(!phones_at(0));
    push("same");
    CHECK(until(here) && fake_hears_step(f, 4, other));
    CHECK(fake_send(f, "share.request", "{\"url\":\"https://a.example/\"}") && until(sent));
    phones_item_done(phones_item(0)->id);
    unpair(f);

    search(f);
    push("pair");
    CHECK(asked() && !shown() && fake_hears_step(f, 1, commit));
    EVAL("document.body.textContent.includes('Waiting for the other device')", "true");
    os_random(nonce, sizeof nonce);
    CHECK(fake_step(f, 2, nonce) && fake_hears_step(f, 3, other) && until(shown));
    fake_shown(f, false, nonce, other, key);
    CHECK_STR(str_c(phones_guest(0)->key), str_c(key));
    u8 all[96];
    fake_certs(f, false, all);
    memcpy(all + 64, other, 32);
    fake_hash("GigaBrowse pairing 1, commitment", all, 3, want);
    CHECK(!memcmp(want, commit, sizeof want));
    rest(30);
    push("same");
    CHECK(fake_hears_step(f, 4, other) && !phones_at(0));
    CHECK(fake_step(f, 4, NULL) && until(here));
    unpair(f);
}

/**
 * Our own browser and we ask at the same time.
 * @param f (FakePhone*)
 * @return (void)
 */
static void both_ask(FakePhone* f) {
    u8 nonce[32], commit[32], theirs[32], other[32], certs[64];
    char key[9];
    search(f);
    push("pair");
    os_random(nonce, sizeof nonce);
    fake_commit(f, nonce, commit);
    CHECK(fake_hears_step(f, 1, theirs) && fake_step(f, 1, commit));
    fake_certs(f, true, certs);
    const bool leads = memcmp(certs, certs + 32, 32) < 0;
    if (leads)
        CHECK(fake_hears_step(f, 2, other) && fake_step(f, 3, nonce));
    else
        CHECK(fake_step(f, 2, nonce) && fake_hears_step(f, 3, other));
    CHECK(until(shown));
    fake_shown(f, leads, nonce, other, key);
    CHECK_STR(str_c(phones_guest(0)->key), str_c(key));
    CHECK(fake_send(f, "pair", "{\"pair\":false}") && until(not_asked));
}

/**
 * Two browsers call each other at once: the connection of the smaller id stays.
 * @param f (FakePhone*)
 * @return (void)
 */
static void both_call(FakePhone* f) {
    FakePhone two = *f;
    char id[64]   = "";
    fake_hang_up(f);
    two.ssl = NULL, two.fd = -1, two.in = two.peer = (Buf){0};
    phones_seek(false);
    phones_seek(true);
    const int got = called(f);
    CHECK(got >= 0 && comes(f) && until(guest));
    const u32 was = phones_guest(0)->conn;
    CHECK(fake_answered(&two, got));
    X509_NAME_oneline(X509_get_subject_name(SSL_get0_peer_certificate(two.ssl)), id, sizeof id);
    const bool ours_stays = strcmp(id + strlen("/CN="), f->id) < 0;
    CHECK(sent_away(ours_stays ? f : &two));
    CHECK(guest() && !phones_guest(1) && (phones_guest(0)->conn != was) == ours_stays);
    fake_hang_up(&two);
    buf_free(&two.in);
    buf_free(&two.peer);
}

/**
 * What somebody in between could try with us.
 * @param f (FakePhone*)
 * @return (void)
 */
static void in_between(FakePhone* f) {
    u8 some[32] = {1};
    search(f);
    CHECK(!device_asks(f, true) && sent_away(f) && !comes(f));
    EVAL("document.querySelector('.bad').textContent.includes('did not follow')", "true");

    search(f);
    CHECK(fake_send(f, "pair", "{\"pair\":true,\"timestamp\":1766800000}"));
    CHECK(hears(f, S("\"pair\":false")) && !asked());
    push("pair");
    CHECK(fake_hears_step(f, 1, some) && fake_send(f, "pair", "{\"pair\":true}"));
    CHECK(hears(f, S("\"pair\":false")));
    phones_answer(phones_guest(0)->conn, true);
    CHECK(!asked() && guest() && !phones_at(0));

    f->ours = false;
    search(f);
    EVAL("document.body.textContent.includes('Only the weaker way')", "true");
    CHECK(fake_step(f, 1, some) && hears(f, S("\"pair\":false")) && !asked());
    push("pair");
    CHECK(shown() && strlen(phones_guest(0)->key) == 8);
    EVAL("document.querySelector('.bad').textContent.includes('do not connect')", "true");
    picture("weaker");
    phones_answer(phones_guest(0)->conn, false);
    f->ours = true;

    search(f);
    for (int i = 0; i < 3; i++) {
        CHECK(fake_step(f, 1, some) && fake_hears_step(f, 2, some));
        CHECK(fake_send(f, "pair", "{\"pair\":false}") && until(not_asked));
    }
    CHECK(fake_step(f, 1, some) && hears(f, S("\"pair\":false")) && !asked());
    EVAL("document.querySelector('.bad').textContent.includes('too often')", "true");

    search(f);
    visit("localhost", "/none");
    CHECK(fake_step(f, 1, some) && hears(f, S("\"pair\":false")) && !asked());
    win_command(app.wins.p[0], CMD_PHONE);
    rest(50);
    CHECK(fake_step(f, 1, some) && fake_hears_step(f, 2, some) && asked());
    time_shift(6000, 6000);
    CHECK(until(not_asked) && hears(f, S("\"pair\":false")));
    CHECK(fake_step(f, 3, some));
    rest(50);
    CHECK(guest() && !asked() && !phones_at(0));
    phones_seek(false);
}

/**
 * Pairings end from both sides.
 * @param a (FakePhone*)
 * @param b (FakePhone*)
 * @return (void)
 */
static void ends(FakePhone* a, FakePhone* b) {
    CHECK(fake_send(b, "pair", "{\"pair\":false}") && sent_away(b));
    CHECK(phones_at(0) && !phones_at(1));
    phones_drop(ID_A);
    CHECK(hears(a, S("\"pair\":false")) && !phones_at(0));
    CHECK(sent_away(a));
    CHECK(!comes(a));
}

/**
 * What is kept is there after a new start, and nothing listens elsewhere.
 * @param f (FakePhone*)
 * @return (void)
 */
static void moves(FakePhone* f) {
    phones_seek(true);
    CHECK(comes(f) && until(guest));
    phones_ask(phones_guest(0)->conn);
    phones_answer(phones_guest(0)->conn, true);
    CHECK(fake_send(f, "pair", "{\"pair\":true}") && until(here));
    app_free();
    begin();
    CHECK(until(listens) && phones_at(0) && !strcmp(phones_at(0)->id, ID_A));
    CHECK(comes(f) && until(here));
    pdoor_look_ms = 20;
    phones_rename(S("Table"));
    CHECK(until(listens) && comes(f) && until(here));
    router_mac = 9;
    CHECK(until(silent) && until(away) && sent_away(f));
    CHECK(!state().own && dial() < 0);
    router_mac = 0;
    rest(100);
    CHECK(!*state().net);
    router_mac = 1;
    CHECK(until(listens));
    phones_own_net(false);
    rest(50);
    CHECK(!listens() && !state().own && dial() < 0);
    win_command(app.wins.p[0], CMD_PHONE);
    rest(50);
    push("leave");
    push("end");
    CHECK(!state().on && !phones_at(0) && !secret_stand_in.phones.n && !app.prof.set.phones);
    looks = 0;
    rest(150);
    CHECK(!looks);
}

/**
 * Somebody who connects all the time and says nothing does not keep a phone out for long.
 * @return (void)
 */
static void crowd(void) {
    int s[12], open = 0;
    for (size_t i = 0; i < ARRAY_LEN(s); i++)
        s[i] = dial();
    rest(100);
    for (size_t i = 0; i < ARRAY_LEN(s); i++) {
        char c;
        const ptrdiff_t n = s[i] < 0 ? 0 : os_recv(s[i], &c, 1);
        open += n < 0 && os_net_error() == EAGAIN;
        if (s[i] >= 0)
            os_sock_close(s[i]);
    }
    CHECK(open == 2);
    rest(50);
}

#define HEAD "<!doctype html><body style='margin:30px'>"
static Route routes[] = {
    {"/none", "text/html", HEAD "<p>Nothing here</p>", 0, 0, 0, 0},
    {"/code", "text/html", HEAD "<input id=c autocomplete=one-time-code>", 0, 0, 0, 0},
    {0}};

/**
 * Test the files for secrets, one for each kind.
 * @return (void)
 */
static void in_a_file(void) {
    char name[4096], other[4096];
    Buf out = {0};
    secret_named(SECRET_PHONES, fx_dir, name, sizeof name);
    secret_named(SECRET_SYNC, fx_dir, other, sizeof other);
    CHECK(secret_file_read(name, &out) == SECRET_NONE);
    CHECK(secret_file_write(name, S("the first")) == SECRET_OK);
    CHECK(secret_file_write(name, S("key")) == SECRET_OK);
    CHECK(secret_file_read(name, &out) == SECRET_OK && str_eq(buf_str(&out), S("key")));
    secret_free(&out);
    CHECK(secret_file_read(other, &out) == SECRET_NONE);
    CHECK(secret_file_write(name, S("")) == SECRET_OK);
    CHECK(secret_file_read(name, &out) == SECRET_NONE);
    CHECK(secret_file_write(name, S("")) == SECRET_OK);
    CHECK(secret_file_write("phones:", S("key")) == SECRET_FAILED);
    secret_free(&out);
}

static bool seal_fails;

/**
 * Stand in for the key of the system: turns bits around.
 * @param open (bool)
 * @param in (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool fake_seal(bool open, Str in, Buf* out) {
    for (size_t i = 0; i < in.n && !seal_fails; i++)
        buf_putc(out, (char)(in.p[i] ^ 0x55));
    return !seal_fails;
}

/**
 * Tell whether the file of the pairing holds a text as it is.
 * @param text (Str)
 * @return (bool)
 */
static bool plain_there(Str text) {
    char path[4096];
    Buf raw = {0};
    snprintf(path, sizeof path, "%s/secret-%d", fx_dir, SECRET_PHONES);
    const bool there = file_read(path, &raw) && str_find(buf_str(&raw), text) >= 0;
    buf_free(&raw);
    return there;
}

/**
 * Test files that are sealed, also one that was plain and one without its key.
 * @return (void)
 */
static void in_a_sealed_file(void) {
    char name[4096];
    Buf out = {0};
    secret_named(SECRET_PHONES, fx_dir, name, sizeof name);
    CHECK(secret_file_write(name, S("old key")) == SECRET_OK && plain_there(S("old key")));
    secret_seal = fake_seal;
    seal_fails  = true;
    CHECK(secret_file_read(name, &out) == SECRET_OK && str_eq(buf_str(&out), S("old key")));
    secret_free(&out);
    seal_fails = false;
    CHECK(secret_file_read(name, &out) == SECRET_OK && str_eq(buf_str(&out), S("old key")));
    CHECK(!plain_there(S("old key")));
    secret_free(&out);
    CHECK(secret_file_read(name, &out) == SECRET_OK && str_eq(buf_str(&out), S("old key")));
    secret_free(&out);
    seal_fails = true;
    CHECK(secret_file_read(name, &out) == SECRET_FAILED);
    CHECK(secret_file_write(name, S("new key")) == SECRET_FAILED && !plain_there(S("new key")));
    seal_fails = false;
    CHECK(secret_file_read(name, &out) == SECRET_OK && str_eq(buf_str(&out), S("old key")));
    secret_free(&out);
    secret_seal = NULL;
    CHECK(secret_file_read(name, &out) == SECRET_FAILED);
    CHECK(secret_file_write(name, S("")) == SECRET_OK);
    secret_free(&out);
}

/**
 * What the commands are called on a phone, where the other device is a computer.
 * @return (void)
 */
static void titles(void) {
    CHECK(!strcmp(phones_title(CMD_PHONE_SEND, "x", true), "Send to Computer"));
    CHECK(!strcmp(phones_title(CMD_PHONE, "x", true), "Connect a Computer"));
    CHECK(!strcmp(phones_title(CMD_PHONE, "x", false), "x"));
    CHECK(!strcmp(phones_title(CMD_FIND, "x", true), "x"));
}

/**
 * More networks than are kept: the last one counts, and the oldest is forgotten.
 * @return (void)
 */
static void many_nets(void) {
    char first[33];
    router_mac = 100;
    CHECK(!phones_switch(true, S("Desk")) && until(placed));
    rest(50);
    phones_own_net(true);
    CHECK(until(listens));
    snprintf(first, sizeof first, "%s", state().net);
    for (int i = 0; i < PHONE_NETS; i++) {
        router_mac++;
        CHECK(until(silent) && until(placed));
        phones_own_net(true);
        CHECK(until(listens) && state().own);
    }
    CHECK(!phones_net(PHONE_NETS));
    for (size_t i = 0; phones_net(i); i++)
        CHECK(strcmp(phones_net(i)->id, first));
}

/**
 * Run all.
 * @return (int)
 */
int main(void) {
    FakePhone a, b;
    alarm(240);
    pdoor_near    = near_here;
    pdoor_any     = true;
    OsAddr free_a = {.ip = {127, 0, 0, 1}}, free_b = free_a;
    const int one = os_listen(&free_a), two = os_listen(&free_b);
    pdoor_udp  = free_a.port;
    calls_port = free_b.port;
    os_sock_close(one);
    os_sock_close(two);
    fake_new(&a, ID_A, "Pixel", true, turn);
    fake_new(&b, ID_B, "iPhone", false, turn);
    fx_folder(fx_dir);
    setenv("HOME", fx_dir, 1);
    CHECK(scratch_free(fx_dir));
    fx_start(routes);
    links_start();
    titles();
    in_a_file();
    in_a_sealed_file();
    quiet(&a);
    phone_asks(&a);
    phone_sends(&a);
    code_comes(&a);
    page_goes(&a);
    comes_back(&a);
    we_ask(&b);
    crowd();
    ends(&a, &b);
    fake_hang_up(&b);
    b.ours = true;
    our_own(&b);
    both_ask(&b);
    both_call(&b);
    in_between(&b);
    fake_hang_up(&b);
    moves(&a);
    many_nets();
    fake_free(&a);
    fake_free(&b);
    fx_end();
    TEST_DONE();
}
