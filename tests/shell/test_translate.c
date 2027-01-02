#include "../../src/shell/translate.h"
#include "sandbox.h"
#include "json.h"
#include "net.h"
#include "../scratch.h"
#include "../test.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <unistd.h>

typedef enum { SAY_OK, SAY_LIMIT, SAY_WARNING, SAY_BROKEN } Mode;

static struct {
    int fd, port;
    atomic_int mode, asked;
    pthread_mutex_t lock;
    Buf log;
    size_t longest;
} g_srv = {.lock = PTHREAD_MUTEX_INITIALIZER};

static int g_questions;
static bool g_far;
static bool g_yes;
static Buf g_question;

#define MARKUP                                                                                     \
    "<!doctype html><html lang=fr><body style='margin:0'>"                                         \
    "<h1 id=a>Bonjour le monde</h1><p id=b>  Une <b>maison</b>\n bleue </p>"                       \
    "<textarea id=c>secret-textarea</textarea><input value=secret-input>"                          \
    "<input type=password value=secret-password>"                                                  \
    "<div contenteditable>secret-editable</div><div role=textbox>secret-role</div>"                \
    "<select><option>secret-option</option></select>"                                              \
    "<p translate=no>secret-no</p><p class=notranslate>secret-class</p><pre>secret-code</pre>"     \
    "<p style='display:none'>secret-unshown</p><p style='visibility:hidden'>secret-invisible</p>"  \
    "<p style='-webkit-text-security:disc'>secret-masked</p>"                                      \
    "<p>user@secret.example</p>"                                                                   \
    "<div id=h><span>secret-slotted</span></div><div id=s></div>"                                  \
    "<script>h.attachShadow({mode:'open'}).innerHTML='<div contenteditable><slot></slot></div>';"  \
    "s.attachShadow({mode:'closed'}).innerHTML='<p>Dans l\\'ombre</p>'</script>"                   \
    "<iframe src='/frame'></iframe><iframe src='http://127.0.0.1:%d/other'></iframe>"              \
    "<div style='height:4000px'></div><p id=d>Tout en bas de la page</p>"                          \
    "<script>setInterval(()=>document.title=['a','b','d'].map(i=>"                                 \
    "document.getElementById(i).textContent.replace(/\\s+/g,' ').trim()).join('|'),30)</script>"

static char g_markup[4000];
static char g_long[3000];

/**
 * Write what the fake service answers to one request.
 * @param req (const char*) all of it
 * @param out (Buf*) the body
 * @return (void)
 */
static void answer(const char* req, Buf* out) {
    const bool own   = !strncmp(req, "POST /translate ", 16);
    const char* from = strstr(req, own ? "\"q\":\"" : "/get?q=");
    const int mode   = atomic_load(&g_srv.mode);
    Buf q = {0}, said = {0};
    if (from && own)
        buf_put(&q, from + 5, strcspn(from + 5, "\""));
    if (from && !own) {
        for (const char* p = from + 7; *p && *p != '&'; p++)
            buf_putc(&q, *p == '+' ? ' ' : *p);
        url_percent_decode(buf_str(&q), &said);
        q.n = 0;
        buf_puts(&q, buf_str(&said));
        said.n = 0;
    }
    g_srv.longest = MAX(g_srv.longest, q.n);
    buf_puts(&said, S("EN "));
    buf_puts(&said, buf_str(&q));
    if (mode == SAY_BROKEN)
        buf_puts(out, S("<html>no"));
    else if (mode == SAY_LIMIT)
        buf_puts(out, S("{\"responseData\":{\"translatedText\":\"\"},\"responseStatus\":\"429\"}"));
    else {
        buf_puts(out,
                 own ? S("{\"translatedText\":") : S("{\"responseData\":{\"translatedText\":"));
        json_quote(out, mode == SAY_WARNING ? S("MYMEMORY WARNING: YOU USED ALL") : buf_str(&said));
        buf_puts(out, own ? S("}") : S("},\"responseStatus\":200}"));
    }
    buf_free(&q);
    buf_free(&said);
}

/**
 * Serve one connection: the page, its frames, or the service.
 * @param arg (void*) the socket
 * @return (void*)
 */
static void* serve(void* arg) {
    const int fd = (int)(intptr_t)arg;
    char req[8192];
    size_t n = 0;
    while (n < sizeof req - 1) {
        const ssize_t k = recv(fd, req + n, sizeof req - 1 - n, 0);
        if (k <= 0)
            break;
        n += (size_t)k;
        req[n]            = 0;
        const char* end   = strstr(req, "\r\n\r\n");
        const char* have  = strcasestr(req, "content-length:");
        const size_t body = have ? (size_t)atoi(have + 15) : 0;
        if (end && n >= (size_t)(end + 4 - req) + body)
            break;
    }
    req[n]             = 0;
    Buf body           = {0};
    const char* type   = "text/html";
    const bool service = !strncmp(req, "GET /get?", 9) || !strncmp(req, "POST /translate ", 16);
    if (service) {
        pthread_mutex_lock(&g_srv.lock);
        buf_puts(&g_srv.log, str_c(req));
        answer(req, &body);
        pthread_mutex_unlock(&g_srv.lock);
        atomic_fetch_add(&g_srv.asked, 1);
        type = "application/json";
    } else if (!strncmp(req, "GET /design ", 12))
        buf_puts(&body, S("<p>secret-written<script>document.designMode='on'</script>"));
    else if (!strncmp(req, "GET /page ", 10))
        buf_puts(&body, str_c(g_markup));
    else if (!strncmp(req, "GET /long ", 10))
        buf_puts(&body, str_c(g_long));
    else if (!strncmp(req, "GET /frame ", 11))
        buf_puts(&body, S("<p>secret-same-site-frame"));
    else if (!strncmp(req, "GET /other ", 11))
        buf_puts(&body, S("<p>secret-other-site-frame"));
    char head[200];
    const int h = snprintf(head, sizeof head,
                           "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
                           "Cache-Control: no-store\r\nConnection: close\r\n\r\n",
                           type, body.n);
    send(fd, head, (size_t)h, 0);
    send(fd, body.p, body.n, 0);
    buf_free(&body);
    close(fd);
    return NULL;
}

/**
 * Accept connections as long as the test runs.
 * @param arg (void*)
 * @return (void*)
 */
static void* accepting(void* arg) {
    for (;;) {
        const int fd = accept(g_srv.fd, NULL, NULL);
        if (fd < 0)
            return arg;
        pthread_t t;
        pthread_create(&t, NULL, serve, (void*)(intptr_t)fd);
        pthread_detach(t);
    }
}

/**
 * Open the fake server on a free port of this computer.
 * @return (bool)
 */
static bool listening(void) {
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len         = sizeof at;
    pthread_t t;
    g_srv.fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_srv.fd < 0 || bind(g_srv.fd, (struct sockaddr*)&at, sizeof at) || listen(g_srv.fd, 32) ||
        getsockname(g_srv.fd, (struct sockaddr*)&at, &len))
        return false;
    g_srv.port = ntohs(at.sin_port);
    return !pthread_create(&t, NULL, accepting, NULL);
}

/**
 * Stand in for the dialog that asks whether the text may go.
 * @param w (Win*)
 * @param heading (const char*)
 * @param msg (Str)
 * @return (bool)
 */
static bool asked(Win* w, const char* heading, Str msg) {
    g_questions++;
    g_question.n = 0;
    buf_puts(&g_question, msg);
    return g_yes;
}

/**
 * Return the tab in front.
 * @return (Tab*)
 */
static Tab* front(void) { return win_tab(app.wins.p[0]); }

/**
 * Let what is due happen.
 * @param ms (f64)
 * @return (void)
 */
static void rest(f64 ms) {
    for (const f64 end = now_ms() + ms; now_ms() < end;) {
        app_pump(4);
        win_frame(app.wins.p[0], now_ms());
        os_sleep(2);
    }
}

/**
 * Wait until the title of the tab, which its page writes from its text, has or lacks a part.
 * @param part (const char*)
 * @param want (bool)
 * @return (bool)
 */
static bool title_shows(const char* part, bool want) {
    for (const f64 end = now_ms() + 8000; now_ms() < end; rest(30)) {
        const char* t = front()->title;
        if (t && (strstr(t, part) != NULL) == want)
            return true;
    }
    fprintf(stderr, "title \"%s\", wanted %s\"%s\"\n", front()->title, want ? "" : "no ", part);
    return false;
}

/**
 * Open a page of the fake server in the front tab.
 * @param path (const char*)
 * @return (void)
 */
static void open_page(const char* path) {
    char url[200];
    snprintf(url, sizeof url, "http://localhost:%d%s", g_srv.port, path);
    set_z(&front()->url, str_c(url));
    page_navigate(front()->page, str_c(url));
    rest(900);
}

/**
 * Tell whether the service was sent a text.
 * @param part (const char*)
 * @return (bool)
 */
static bool sent(const char* part) {
    pthread_mutex_lock(&g_srv.lock);
    const bool got = str_find(buf_str(&g_srv.log), str_c(part)) >= 0;
    pthread_mutex_unlock(&g_srv.lock);
    return got;
}

/**
 * Forget what the service was sent.
 * @return (void)
 */
static void forget_log(void) {
    pthread_mutex_lock(&g_srv.lock);
    g_srv.log.n = 0;
    pthread_mutex_unlock(&g_srv.lock);
    atomic_store(&g_srv.asked, 0);
}

/**
 * Nothing goes before the command, nor when the user says no; then the text on the screen goes,
 * without anything typed, hidden or framed, and comes back translated and back again.
 * @return (void)
 */
static void opt_in(void) {
    forget_log();
    open_page("/page");
    CHECK(title_shows("Bonjour le monde|", true));
    CHECK(page_is_far(front()->page) == g_far);
    CHECK(atomic_load(&g_srv.asked) == 0 && translate_can(front()));
    g_yes       = false;
    g_questions = 0;
    translate_start(app.wins.p[0]);
    rest(300);
    CHECK(g_questions == 1 && atomic_load(&g_srv.asked) == 0 && !translate_shown(front()));
    CHECK(str_find(buf_str(&g_question), S("MyMemory")) >= 0);
    CHECK(str_find(buf_str(&g_question), S("partners")) >= 0);
    g_yes = true;
    win_command(app.wins.p[0], CMD_TRANSLATE);
    CHECK(title_shows("EN Bonjour le monde|EN Une EN maison EN bleue|Tout en bas", true));
    rest(900);
    CHECK(sent("Bonjour") && sent("maison") && sent("ombre"));
    CHECK(!sent("secret") && !sent("Tout") && !sent("EN+") && !sent("de+la+page"));
    CHECK(sent("langpair=fr%7Cen"));
    CHECK(!sent("Cookie:") && !sent("cookie:") && !sent("Referer:") && !sent("referer:"));
    win_command(app.wins.p[0], CMD_SHOW_ORIGINAL);
    CHECK(title_shows("Bonjour le monde|Une maison bleue|Tout en bas", true));
    CHECK(!translate_shown(front()));
}

/**
 * Text that is scrolled to is translated then, what was translated is not sent again, and agreeing
 * once is enough, but not in a private window.
 * @return (void)
 */
static void further(void) {
    forget_log();
    g_questions = 0;
    translate_start(app.wins.p[0]);
    CHECK(g_questions == 0 && title_shows("EN Bonjour le monde|", true));
    rest(900);
    CHECK(atomic_load(&g_srv.asked) == 0);
    page_scroll_to(front()->page, 0, 10000, false);
    if (page_is_far(front()->page))
        page_scroll_pos(front()->page, &(f32){0}, &(f32){0});
    CHECK(title_shows("|EN Tout en bas de la page", true));
    CHECK(sent("Tout") && !sent("Bonjour") && !sent("secret"));
    translate_original(app.wins.p[0]);
    CHECK(title_shows("EN ", false));
    app.prof.incognito = true;
    g_yes              = false;
    forget_log();
    translate_start(app.wins.p[0]);
    translate_start(app.wins.p[0]);
    rest(300);
    CHECK(g_questions == 2 && atomic_load(&g_srv.asked) == 0);
    CHECK(str_find(buf_str(&g_question), S("private window")) >= 0);
    app.prof.incognito = false;
    g_yes              = true;
}

/**
 * The daily limit is said, in either form MyMemory has for it, and nothing more is sent.
 * @param mode (Mode)
 * @param say (const char*) what the note to the user has
 * @return (void)
 */
static void refused(Mode mode, const char* say) {
    open_page("/page");
    forget_log();
    atomic_store(&g_srv.mode, mode);
    app.wins.p[0]->toast.until = 0;
    translate_start(app.wins.p[0]);
    rest(1500);
    CHECK(atomic_load(&g_srv.asked) == 1);
    CHECK(app.wins.p[0]->toast.text && strstr(app.wins.p[0]->toast.text, say));
    CHECK((translate_state(front()) == TR_LIMITED) == (mode != SAY_BROKEN));
    CHECK(title_shows("Bonjour le monde|", true) && !strstr(front()->title, "EN "));
    atomic_store(&g_srv.mode, SAY_OK);
}

/**
 * A long text goes in requests of at most 500 bytes, and comes back whole.
 * @return (void)
 */
static void long_text(void) {
    open_page("/long");
    forget_log();
    g_srv.longest = 0;
    translate_start(app.wins.p[0]);
    CHECK(title_shows("EN Phrase numero 0 ici.", true));
    CHECK(title_shows("Phrase numero 39 ici.", true));
    CHECK(atomic_load(&g_srv.asked) >= 2 && g_srv.longest <= TR_PIECE_MOST);
}

/**
 * A server of one's own gets a POST as LibreTranslate takes it, after the user agrees to it.
 * @return (void)
 */
static void own_server(void) {
    snprintf(app.prof.set.translate_url, sizeof app.prof.set.translate_url, "http://127.0.0.1:%d/",
             g_srv.port);
    open_page("/page");
    forget_log();
    g_questions = 0;
    translate_start(app.wins.p[0]);
    CHECK(g_questions == 1 && str_find(buf_str(&g_question), S("127.0.0.1")) >= 0);
    CHECK(str_find(buf_str(&g_question), S("MyMemory")) < 0);
    CHECK(title_shows("EN Bonjour le monde|", true));
    CHECK(sent("POST /translate ") && !sent("/get?") && !sent("secret"));
    CHECK(sent("application/json"));
    CHECK(sent("\"source\":\"fr\",\"target\":\"en\""));
    app.prof.set.translate_url[0] = 0;
}

/**
 * Leaving the page ends its translation, also while a request is on the way; the settings have
 * their part.
 * @return (void)
 */
static void left(void) {
    open_page("/page");
    translate_start(app.wins.p[0]);
    app_pump(4);
    open_page("/long");
    forget_log();
    rest(900);
    CHECK(!translate_shown(front()) && atomic_load(&g_srv.asked) == 0);
    win_command(app.wins.p[0], CMD_SETTINGS);
    rest(600);
    CHECK(!translate_can(front()));
    CHECK(page_spot(front()->page, S("#translation"), &(Rect){0}));
}

/**
 * A document that the user writes in has nothing to translate.
 * @return (void)
 */
static void writing(void) {
    open_page("/design");
    forget_log();
    translate_start(app.wins.p[0]);
    rest(900);
    CHECK(atomic_load(&g_srv.asked) == 0);
    translate_original(app.wins.p[0]);
}

/**
 * Check what the request and answer code does with odd input.
 * @return (void)
 */
static void parts(void) {
    CHECK(translate_url_ok(S("https://t.example/api")));
    CHECK(translate_url_ok(S("http://localhost:5000")));
    CHECK(translate_url_ok(S("http://[::1]:5000")));
    CHECK(!translate_url_ok(S("http://t.example")));
    CHECK(!translate_url_ok(S("http://192.168.1.2")));
    CHECK(!translate_url_ok(S("https://u:p@t.example")));
    CHECK(!translate_url_ok(S("https://t.example/?a=1")));
    CHECK(!translate_url_ok(S("file:///etc/passwd")));
    Buf out = {0};
    CHECK(translate_answer(S(""), 429, S(""), &out) == TR_LIMIT);
    CHECK(translate_answer(S(""), 200, S("{\"quotaFinished\":true}"), &out) == TR_LIMIT);
    CHECK(translate_answer(S(""), 200,
                           S("{\"responseData\":{\"translatedText\":\"INVALID\"},"
                             "\"responseStatus\":\"403\"}"),
                           &out) == TR_FAILED);
    CHECK(translate_answer(S(""), 200,
                           S("{\"responseData\":{\"translatedText\":\"PLEASE SELECT TWO DISTINCT "
                             "LANGUAGES\"},\"responseStatus\":\"403\"}"),
                           &out) == TR_SAME);
    CHECK(translate_answer(S("x"), 500, S("{\"translatedText\":\"a\"}"), &out) == TR_FAILED);
    CHECK(out.n == 0);
    CHECK(translate_cut(S("One. Two three"), 9) == 4);
    CHECK(translate_cut(S("abcd efgh"), 7) == 4);
    CHECK(translate_cut(S("ab\xC3\xA9\xC3\xA9"), 5) == 4);
    CHECK(translate_cut(S("short"), 500) == 5);
    buf_free(&out);
}

/**
 * Run the checks that need a page.
 * @return (void)
 */
static void with_page(void) {
    app.prof.set.translate_agreed[0] = 0;
    app.prof.set.translate_url[0]    = 0;
    opt_in();
    further();
    refused(SAY_LIMIT, "daily limit");
    refused(SAY_WARNING, "daily limit");
    refused(SAY_BROKEN, "did not answer");
    long_text();
    own_server();
    writing();
    left();
}

/**
 * Fill the pages that the server gives.
 * @return (void)
 */
static void write_pages(void) {
    snprintf(g_markup, sizeof g_markup, MARKUP, g_srv.port);
    Buf b = {0};
    buf_puts(&b, S("<!doctype html><html lang=fr><p id=a>"));
    for (int i = 0; i < 40; i++)
        buf_printf(&b, "Phrase numero %d ici. ", i);
    buf_puts(&b, S("</p><script>setInterval(()=>document.title=a.textContent,30)</script>"));
    snprintf(g_long, sizeof g_long, STR_FMT, STR_ARG(buf_str(&b)));
    buf_free(&b);
}

/**
 * Run all checks, with pages in this process and then in processes of their own.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    UNUSED(argc);
    ScratchPath dir;
    char child[700];
    static char service[100];
    snprintf(child, sizeof child, "%s", argv[0]);
    char* at = strstr(child, "tests/");
    if (!at || !scratch_new(dir, "cbtranslate") || !listening())
        return 1;
    snprintf(at, sizeof child - (size_t)(at - child), "browser-child");
    snprintf(service, sizeof service, "http://127.0.0.1:%d/get", g_srv.port);
    translate_default = service;
    translate_ask     = asked;
    write_pages();
    parts();
    sandbox_set_program(child);
    for (int far = 0; far < 2; far++) {
        bool busy;
        g_far = far != 0;
        CHECK(app_init(dir, false, &busy));
        browser_use_processes(app.b, far != 0);
        app_open_initial(NULL, 0);
        win_resize(app.wins.p[0], 1000, 700, 1);
        rest(100);
        CHECK(!far || (strstr(app.prof.set.translate_agreed, "127.0.0.1") != NULL));
        with_page();
        app_free();
    }
    buf_free(&g_question);
    CHECK(scratch_free(dir));
    TEST_DONE();
}
