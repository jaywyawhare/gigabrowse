#include "input_page.h"
#include "server.h"

static struct {
    int n;
    LoginSent s;
    char user[80], pass[80];
} sent;

/**
 * Keep a copy of what was sent (PageHost.login_sent).
 * @param ud (void*)
 * @param s (const LoginSent*)
 * @return (void)
 */
static void h_sent(void* ud, const LoginSent* s) {
    UNUSED(ud);
    sent.n++;
    sent.s = *s;
    snprintf(sent.user, sizeof sent.user, STR_FMT, STR_ARG(s->user));
    snprintf(sent.pass, sizeof sent.pass, STR_FMT, STR_ARG(s->pass));
    sent.s.user = str_c(sent.user);
    sent.s.pass = str_c(sent.pass);
}

/**
 * Replace the page by a new one of 800 by 600 that tells of sign-ins.
 * @return (void)
 */
static void renew(void) {
    if (P)
        page_free(P);
    memset(&M, 0, sizeof M);
    memset(&sent, 0, sizeof sent);
    P = page_new(B, &(PageHost){.login_sent = h_sent, .console = h_console}, 800, 600, 1);
}

/**
 * Show markup at an address, with the focus in the tab.
 * @param html (const char*)
 * @param url (const char*)
 * @return (void)
 */
static void show(const char* html, const char* url) {
    renew();
    page_load_html(P, str_c(html), str_c(url));
    page_focus(P, true);
    page_run(P, 2000);
}

#define SITE "https://example.com/login"

/**
 * Return what the field with the focus is.
 * @return (LoginSpot) page 0 when it is nothing
 */
static LoginSpot spot(void) {
    LoginSpot s;
    page_login_at(P, &s);
    return s;
}

/**
 * Fill the form of the focused field with "ann" and "pw".
 * @param fresh (bool)
 * @return (bool)
 */
static bool fill(bool fresh) {
    const LoginSpot s = spot();
    return s.page && page_login_fill(P, &s, S("ann"), S("pw"), fresh);
}

/**
 * Check a plain form: both fields lead to it, and it is filled as if typed.
 * @return (void)
 */
static void t_plain(void) {
    show("<input id=q type=search><form><input id=mail type=email><input id=p type=password "
         "maxlength=9 minlength=4 passwordrules='required: upper'><button id=b>Go</button></form>"
         "<script>var L = []; for (const i of [mail, p]) for (const t of ['beforeinput', 'input', "
         "'change']) i.addEventListener(t, e => L.push(e.target.id + t + e.isTrusted))</script>",
         SITE);
    CHECK(!spot().page);
    click("q");
    CHECK(!spot().page);
    click("mail");
    LoginSpot s = spot();
    CHECK(s.page && !s.barred && !s.fresh && s.user == el("mail") && s.pass == el("p"));
    CHECK_STR(str_c(s.origin), S("https://example.com"));
    CHECK_STR(str_c(s.rules), S("required: upper"));
    CHECK(s.least == 4 && s.most == 9);
    const Rect r = rect("mail");
    CHECK(fabsf(s.r.x - r.x) < 1 && fabsf(s.r.y - r.y) < 1 && fabsf(s.r.w - r.w) < 1);
    click("p");
    CHECK(spot().at == el("p") && spot().user == el("mail"));
    CHECK(!page_login_fill(P, &s, S("ann"), S("pw"), false));
    CHECK(!val("p").n);
    CHECK(fill(false));
    CHECK_STR(val("mail"), S("ann"));
    CHECK_STR(val("p"), S("pw"));
    CHECK_STR(js("L.join()"), S("mailbeforeinputtrue,mailinputtrue,mailchangetrue,"
                                "pbeforeinputtrue,pinputtrue,pchangetrue"));
    page_set_zoom(P, 2);
    page_run(P, 200);
    CHECK(fabsf(spot().r.w - 2 * r.w) < 3);
}

/**
 * Check that a password which a field cuts off is not filled at all, by UTF-16 units.
 * @return (void)
 */
static void t_long(void) {
    static const struct {
        const char *most, *pass;
        LoginFilled did;
    } of[] = {{"4", "12345", FILLED_TOO_LONG},
              {"5", "12345", FILLED_PASSWORD},
              {"0", "1", FILLED_TOO_LONG},
              {"none", "12345", FILLED_PASSWORD},
              {"3", "\xF0\x9F\x94\x91\xF0\x9F\x94\x91", FILLED_TOO_LONG},
              {"4", "\xF0\x9F\x94\x91\xF0\x9F\x94\x91", FILLED_PASSWORD},
              {"99999999999999999999", "12345", FILLED_PASSWORD}};

    for (size_t i = 0; i < ARRAY_LEN(of); i++) {
        char html[200];
        snprintf(html, sizeof html,
                 "<form><input id=u><input id=p type=password maxlength=%s></form>", of[i].most);
        show(html, SITE);
        click("u");
        const LoginSpot s = spot();
        CHECK(page_login_fill(P, &s, S("ann"), str_c(of[i].pass), false) == of[i].did);
        CHECK_STR(val("u"), S("ann"));
        CHECK_STR(val("p"), str_c(of[i].did == FILLED_PASSWORD ? of[i].pass : ""));
    }
    show("<form action=/register><input id=u><input id=p type=password><input id=q type=password "
         "maxlength=4></form>",
         SITE);
    click("p");
    const LoginSpot s = spot();
    CHECK(page_login_fill(P, &s, S(""), S("12345"), true) == FILLED_TOO_LONG);
    CHECK(!val("p").n && !val("q").n);
}

/**
 * Check which field of a form is which, by its type, its words and its number.
 * @return (void)
 */
static void t_kinds(void) {
    show("<form><input id=name><input id=u autocomplete='section-a username'><input id=other>"
         "<input id=p type=password></form>",
         SITE);
    click("p");
    CHECK(spot().user == el("u"));
    show("<form action=/register><input id=u name=nick><input id=p type=password></form>", SITE);
    click("p");
    CHECK(spot().fresh && fill(true) && val("p").n);
    show("<form><input id=u><input id=p type=password><input id=q type=password></form>", SITE);
    click("p");
    CHECK(spot().fresh && !fill(false) == !val("u").n && !val("p").n);
    CHECK(fill(true));
    CHECK_STR(val("q"), S("pw"));
    show("<form><input id=o type=password><input id=p type=password><input id=q type=password>"
         "</form>",
         SITE);
    click("o");
    CHECK(!spot().fresh && fill(false) && val("o").n && !val("p").n && !val("q").n);
    click("q");
    CHECK(spot().fresh && fill(true) && val("p").n && val("q").n);
    show("<form><input id=u><input id=o type=password><input id=p type=password "
         "autocomplete=new-password><input id=q type=password></form>",
         SITE);
    click("p");
    CHECK(spot().fresh && fill(true) && !val("o").n && val("p").n && val("q").n);
    show("<input id=u><input id=p type=password autocomplete=one-time-code>", SITE);
    click("p");
    CHECK(spot().code && !spot().pass && !spot().user && !fill(false));
    show("<input id=a><input id=user_name><input id=find type=search name=user>", SITE);
    click("a");
    CHECK(!spot().page);
    click("find");
    CHECK(!spot().page);
    click("user_name");
    CHECK(spot().page && !spot().pass && fill(false));
    CHECK_STR(val("user_name"), S("ann"));
    show("<div id=h></div><script>h.attachShadow({mode: 'closed'}).innerHTML = '<input "
         "type=email><input type=password>'</script><input id=out type=password>",
         SITE);
    tab(false);
    tab(false);
    CHECK(spot().page && spot().user && spot().pass == spot().at && spot().pass != el("out"));
}

/**
 * Check which fields take a one-time code, and that it gets into one of them or a row of them.
 * @return (void)
 */
static void t_codes(void) {
    static const struct {
        const char* html;
        bool is;
    } of[] = {{"<input id=c autocomplete=one-time-code>", true},
              {"<input id=c name=otp inputmode=numeric>", true},
              {"<input id=c name=totpPin type=tel>", true},
              {"<input id=c name=mfa_code maxlength=6>", true},
              {"<input id=c name=otp type=number>", true},
              {"<input id=c name=otp>", false},
              {"<input id=c name=search type=search maxlength=6>", false},
              {"<input id=c name=otp type=email maxlength=6>", false},
              {"<input id=c name=mfa autocomplete=email maxlength=6>", false},
              {"<input id=c name=city maxlength=6>", false}};

    for (size_t i = 0; i < ARRAY_LEN(of); i++) {
        show(of[i].html, SITE);
        click("c");
        const LoginSpot s = spot();
        CHECK(s.code == of[i].is);
        CHECK(page_code_fill(P, &s, S("012345")) == (of[i].is ? FILLED_PASSWORD : FILLED_NOTHING));
        CHECK_STR(val("c"), str_c(of[i].is ? "012345" : ""));
    }
#define ONE(id) "<input id=" id " type=tel maxlength=1 name=otp" id ">"
    show("<form>" ONE("a") ONE("b") ONE("c") ONE("d") ONE("e") ONE("f") "</form>" ONE("g"), SITE);
    click("a");
    LoginSpot s = spot();
    CHECK(s.code && page_code_fill(P, &s, S("987654")) == FILLED_PASSWORD);
    CHECK_STR(val("a"), S("9"));
    CHECK_STR(val("f"), S("4"));
    CHECK(!val("g").n);
    show("<form>" ONE("a") ONE("b") "</form>", SITE);
    click("a");
    s = spot();
    CHECK(s.code && !page_code_fill(P, &s, S("987654")) && !val("a").n);
    show("<form><input id=p type=password><input id=c autocomplete=one-time-code></form>", SITE);
    click("p");
    CHECK(!spot().code && !page_code_fill(P, &s, S("123456")));
}

/**
 * Check that a focus which the page or the command gives is found, and that seeking skips what
 * cannot be seen.
 * @return (void)
 */
static void t_seek(void) {
    show("<input type=password style='display:none'><input type=password style='opacity:0'><form>"
         "<input id=u><input id=p type=password></form>",
         SITE);
    CHECK(page_login_seek(P) && spot().at == el("u"));
    show("<p>no form", SITE);
    CHECK(!page_login_seek(P));
}

/**
 * Check that a page gets nothing in a password field that the user does not see.
 * @return (void)
 */
static void t_hidden(void) {
    static const char* const tricks[] = {
        "opacity:0",
        "opacity:.05",
        "visibility:hidden",
        "display:none",
        "position:absolute;left:-900px",
        "position:absolute;top:9000px",
        "width:1px;height:1px;padding:0;border:0",
        "transform:scale(.01)",
        "clip-path:inset(50%)",
        "position:absolute;left:0;top:0;z-index:-1",
    };
    for (size_t i = 0; i < ARRAY_LEN(tricks); i++) {
        char html[600];
        snprintf(html, sizeof html,
                 "<body style='margin:0'><div style='position:absolute;left:0;top:0;width:300px;"
                 "height:40px;background:red'></div><form style='padding-top:60px'><input id=u>"
                 "<input id=p type=password style='%s'></form>",
                 tricks[i]);
        show(html, SITE);
        click("u");
        fill(false);
        CHECK_STR(val("u"), S("ann"));
        CHECK_STR(val("p"), S(""));
        if (val("p").n)
            fprintf(stderr, "  %s\n", tricks[i]);
    }
    show("<form><div style='opacity:.1'><input id=p type=password></div><input id=u></form>", SITE);
    click("u");
    fill(false);
    CHECK(!val("p").n);
    show("<div style='width:300px;height:30px;overflow:hidden'><form><input id=u><br><br><br>"
         "<input id=p type=password></form></div>",
         SITE);
    click("u");
    fill(false);
    CHECK(!val("p").n);
    show("<form><input id=u><input id=p type=password readonly></form>", SITE);
    click("u");
    fill(false);
    CHECK(!val("p").n);
}

/**
 * Check that a page that moves, hides, covers or swaps its fields while the user chooses, or as
 * soon as it sees the name, gets no password.
 * @return (void)
 */
static void t_moves(void) {
    static const char* const tricks[] = {
        "p.style.opacity = 0",
        "p.style.position = 'absolute'; p.style.left = '-500px'",
        "p.type = 'text'",
        "p.remove()",
        "p.outerHTML = '<input id=p type=password>'",
        "u.form.insertAdjacentHTML('afterend', '<div style=\"position:fixed;inset:0\">')",
    };
    const char *form  = "<form><input id=u><input id=p type=password></form><script>const old = p;"
                        "</script>",
               *typed = "old.value + (document.getElementById('p')?.value ?? '')";
    for (size_t i = 0; i < ARRAY_LEN(tricks); i++) {
        Buf b = {0};
        show(form, SITE);
        click("u");
        const LoginSpot s = spot();
        js(tricks[i]);
        page_login_fill(P, &s, S("ann"), S("pw"), false);
        CHECK_STR(js(typed), S(""));
        show(form, SITE);
        buf_printf(&b, "u.addEventListener('input', () => { %s }); 1%c", tricks[i], 0);
        js(b.p);
        click("u");
        fill(false);
        CHECK_STR(js(typed), S(""));
        buf_free(&b);
    }
    show(form, SITE);
    click("u");
    LoginSpot s = spot();
    page_load_html(P, str_c(form), S("https://example.com.evil.test/"));
    page_run(P, 1000);
    CHECK(!page_login_fill(P, &s, S("ann"), S("pw"), false));
    click("u");
    const LoginSpot now = spot();
    CHECK_STR(str_c(now.origin), S("https://example.com.evil.test"));
    CHECK(!page_login_fill(P, &s, S("ann"), S("pw"), false) && !val("p").n && !val("u").n);
    show(form, SITE);
    click("u");
    s = spot();
    strcpy(s.origin, "https://other.example");
    CHECK(!page_login_fill(P, &s, S("ann"), S("pw"), false));
    show("<form><input id=u><input id=p type=password></form><script>u.addEventListener('input', "
         "() => { document.open(); document.write('<input id=p type=password>') })</script>",
         SITE);
    click("u");
    fill(false);
    CHECK(!val("p").n);
}

/**
 * Check the origins that have no passwords, and that look-alikes are told apart.
 * @return (void)
 */
static void t_origins(void) {
    static const struct {
        const char *url, *origin;
        bool barred;
    } of[] = {
        {"http://example.com/", "http://example.com", false},
        {"https://example.com:8443/", "https://example.com:8443", false},
        {"https://EXAMPLE.com/", "https://example.com", false},
        {"https://ex\xD0\xB0mple.com/", "https://xn--exmple-4nf.com", false},
        {"file:///tmp/x", "file://", true},
        {"about:blank", "null", true},
    };

    for (size_t i = 0; i < ARRAY_LEN(of); i++) {
        show("<input id=u><input id=p type=password>", of[i].url);
        click("p");
        const LoginSpot s = spot();
        CHECK_STR(str_c(s.origin), str_c(of[i].origin));
        CHECK(s.barred == of[i].barred);
        CHECK(!page_login_fill(P, &s, S("ann"), S("pw"), false) == of[i].barred);
    }
    for (int i = 0; i < 3; i++) {
        static const char* const forms[] = {
            "<form action=http://example.com/in><input id=u><input id=p type=password></form>",
            "<base href=http://example.com/><form action=in><input id=u><input id=p type=password>",
            "<form action=//example.com/in><input id=u><input id=p type=password></form>"};
        show(forms[i], SITE);
        click("p");
        const LoginSpot s = spot();
        CHECK(s.page && s.barred == (i < 2));
        CHECK(!page_login_fill(P, &s, S("ann"), S("pw"), false) == (i < 2));
    }
}

static struct {
    int n, kind;
    bool yes;
    char url[80];
} asked;

/**
 * Answer a question of the engine (PageHost.dialog).
 * @param ud (void*)
 * @param kind (int)
 * @param msg (Str)
 * @param deflt (Str)
 * @param out (Buf*)
 * @return (int)
 */
static int h_ask(void* ud, int kind, Str msg, Str deflt, Buf* out) {
    UNUSED(ud);
    UNUSED(msg);
    UNUSED(out);
    asked.n++;
    asked.kind = kind;
    snprintf(asked.url, sizeof asked.url, STR_FMT, STR_ARG(deflt));
    return asked.yes;
}

/**
 * Check that an encrypted page sends a sign-in form without encryption only when the user agrees:
 * by its action, by that of a button, and when a script changes either after the password is there.
 * @return (void)
 */
static void t_bare(void) {
    static const struct {
        const char *form, *button, *js;
        bool barred;
    } of[] = {
        {"action=http://nowhere.invalid/in", "", "1", true},
        {"", "formaction=http://nowhere.invalid/in", "1", true},
        {"", "", "f.action = 'http://nowhere.invalid/in'", false},
        {"", "", "b.formAction = 'http://nowhere.invalid/in'", false},
        {"", "type=button",
         "b.onclick = () => { f.action = 'http://nowhere.invalid/in'; f.submit() }", false},
    };

    for (size_t i = 0; i < 2 * ARRAY_LEN(of); i++) {
        char html[300];
        snprintf(html, sizeof html,
                 "<form id=f method=post %s><input id=u><input id=p type=password><button id=b "
                 "%s>Go</button>"
                 "</form>",
                 of[i / 2].form, of[i / 2].button);
        renew();
        page_free(P);
        P = page_new(B, &(PageHost){.dialog = h_ask, .console = h_console}, 800, 600, 1);
        page_load_html(P, str_c(html), S(SITE));
        page_focus(P, true);
        page_run(P, 2000);
        memset(&asked, 0, sizeof asked);
        asked.yes = i % 2;
        click("p");
        CHECK(spot().barred == of[i / 2].barred);
        type("pw");
        js(of[i / 2].js);
        CHECK(spot().barred || i / 2 == 4);
        click("b");
        page_run(P, 5000);
        CHECK(asked.n == 1 && asked.kind == DIALOG_BARE);
        CHECK_STR(str_c(asked.url), S("http://nowhere.invalid/in"));
        CHECK_STR(page_url(P)->host, asked.yes ? S("nowhere.invalid") : S("example.com"));
    }
    show("<form><input id=u><input id=p type=password><button formaction=http://localhost/>Go"
         "</button></form><button formaction=http://nowhere.invalid/>Else</button>",
         SITE);
    click("p");
    CHECK(!spot().barred);
    show("<form action=http://127.example.org/><input id=u><input id=p type=password></form>",
         SITE);
    click("p");
    CHECK(spot().barred);

    renew();
    page_free(P);
    P = page_new(B, &(PageHost){.dialog = h_ask, .console = h_console}, 800, 600, 1);
    page_load_html(P, S("<input id=u><input id=p type=password><iframe id=i></iframe>"), S(SITE));
    page_focus(P, true);
    page_run(P, 2000);
    memset(&asked, 0, sizeof asked);
    click("p");
    type("pw");
    js("{const d = i.contentDocument, f = d.createElement('form'); d.body.append(f);"
       "f.action = 'http://nowhere.invalid/in'; f.method = 'post'; f.submit()} 1");
    page_run(P, 1000);
    CHECK(asked.n == 1 && asked.kind == DIALOG_BARE);
}

#define FORM "<body style='margin:0'><form action=/in method=post><input id=u name=u>"
#define PASS "<input id=p name=p type=password><button id=b>Go</button></form>"

static Route routes[] = {
    {"/form", "text/html", FORM PASS, 0, 0, NULL, 0},
    {"/plain", "text/html", "<body style='margin:0'>plain", 0, 0, NULL, 0},
    {"/in", "text/html", "<p>welcome", 0, 0, NULL, 0},
    {"/wrong", "text/html", "<form action=/again method=post><input id=u name=u>" PASS, 0, 0, NULL,
     0},
    {"/again", "text/html", "<p>wrong password" FORM PASS, 0, 0, NULL, 0},
    {"/broken", "text/html", "<form action=/error method=post><input id=u name=u>" PASS, 0, 0, NULL,
     0},
    {"/error", "text/html", "<p>oh no", 0, 500, NULL, 0},
    {.path = NULL}};

/**
 * Load http://HOST/PATH from the test server.
 * @param host (const char*)
 * @param path (const char*)
 * @return (void)
 */
static void go(const char* host, const char* path) {
    char u[200];
    renew();
    snprintf(u, sizeof u, "http://%s:%d%s", host, srv_port, path);
    page_navigate(P, str_c(u));
    CHECK(page_run(P, 8000));
    page_focus(P, true);
}

/**
 * Put a frame with the form over the page, click in its first field and try to fill it.
 * @param host (const char*)
 * @param attr (const char*) of the frame
 * @return (bool) true when the frame got the name and the password
 */
static bool framed(const char* host, const char* attr) {
    char s[500];
    snprintf(s, sizeof s,
             "document.body.innerHTML = `<iframe %s style='position:absolute;left:10px;top:10px;"
             "width:600px;height:200px;border:0' src='http://%s:%d/form'></iframe>`; 1",
             attr, host, srv_port);
    js(s);
    CHECK(page_run(P, 8000));
    at(40, 20);
    click_n(1);
    const LoginSpot l = spot();
    CHECK(l.page && l.page != page_serial(P));
    const bool did = page_login_fill(P, &l, S("ann"), S("pw"), false);
    Buf b          = {0};
    page_eval(page_frame(P, 0), S("u.value + p.value"), &b);
    CHECK(str_eq(buf_str(&b), did ? S("annpw") : S("")));
    CHECK(l.barred == !did);
    buf_free(&b);
    return did;
}

/**
 * Check that only frames of the same site are filled, however deep the others are.
 * @return (void)
 */
static void t_frames(void) {
    go("a.localhost", "/plain");
    CHECK(framed("a.localhost", ""));
    CHECK(framed("www.a.localhost", ""));
    CHECK(!framed("b.localhost", ""));
    CHECK(!framed("a.localhost", "sandbox='allow-scripts allow-forms'"));
    CHECK(framed("a.localhost", "sandbox='allow-scripts allow-same-origin'"));
}

/**
 * Type a name and a password in the form on show.
 * @return (void)
 */
static void enter_both(void) {
    click("u");
    type("bob");
    click("p");
    type("secret");
    CHECK(!sent.n);
}

/**
 * Wait until a sign-in has a result, 8 seconds at most.
 * @return (LoginResult)
 */
static LoginResult result(void) {
    const f64 end = now_ms() + 8000;
    LoginResult r = LOGIN_WAITING;
    while (r == LOGIN_WAITING && now_ms() < end) {
        page_run(P, 50);
        r = page_login_result(P, &sent.s);
    }
    return r;
}

/**
 * Check what the host is told when a form is sent, and what came of it.
 * @return (void)
 */
static void t_sent(void) {
    static const struct {
        const char* path;
        LoginResult r;
    } of[] = {{"/form", LOGIN_PASSED}, {"/wrong", LOGIN_REFUSED}, {"/broken", LOGIN_REFUSED}};

    for (size_t i = 0; i < 2 * ARRAY_LEN(of); i++) {
        go("a.localhost", of[i / 2].path);
        enter_both();
        if (i % 2)
            enter();
        else
            click("b");
        CHECK(sent.n);
        CHECK_STR(str_c(sent.user), S("bob"));
        CHECK_STR(str_c(sent.pass), S("secret"));
        CHECK(str_starts(str_c(sent.s.origin), S("http://a.localhost:")) && !sent.s.fresh);
        CHECK(result() == of[i / 2].r);
    }
}

/**
 * Check forms that are sent by script: when the field goes away it worked, when the password is
 * only shown it did not; and what was not typed is not told.
 * @return (void)
 */
static void t_script(void) {
    const char* page = "<div id=box><input id=u type=email><input id=p type=password><div id=b "
                       "style='cursor:pointer;width:80px'>Sign in</div><button id=eye>eye</button>"
                       "<a id=far href='/forgot'>?</a><p id=text>text</div>"
                       "<script>far.onclick = e => e.preventDefault()</script>";
    show(page, SITE);
    enter_both();
    click("text");
    click("far");
    CHECK(!sent.n);
    js("eye.onclick = () => { p.type = 'text' }; 1");
    click("eye");
    CHECK(sent.n == 1);
    page_run(P, 100);
    CHECK(page_login_result(P, &sent.s) == LOGIN_WAITING);
    js("p.type = 'password'; b.onclick = () => { p.value = ''; fetch('data:,'); setTimeout(() => { "
       "box.innerHTML = 'hello' }, 200) }; 1");
    click("b");
    CHECK(sent.n == 2);
    CHECK_STR(str_c(sent.pass), S("secret"));
    CHECK(page_login_result(P, &sent.s) == LOGIN_WAITING);
    CHECK(result() == LOGIN_PASSED);

    show(page, SITE);
    enter_both();
    js("b.onclick = () => { box.remove() }; 1");
    click("b");
    page_run(P, 100);
    CHECK(sent.n && !sent.s.entered && page_login_result(P, &sent.s) == LOGIN_GONE);
    page_login_sends(P, S(""), S(""));
    CHECK(page_login_result(P, &sent.s) == LOGIN_PASSED);

    show(page, SITE);
    enter_both();
    js("p.onkeydown = e => { if (e.key == 'Enter') box.remove() }; 1");
    enter();
    page_run(P, 100);
    CHECK(sent.n == 1 && sent.s.entered && page_login_result(P, &sent.s) == LOGIN_GONE);

    show(page, SITE);
    click("u");
    js("u.value = 'eve'; p.value = 'planted'; 1");
    click("p");
    click("b");
    enter();
    CHECK(!sent.n);

    show("<input id=u type=email><button id=b>Next</button>", SITE);
    click("u");
    type("bob");
    click("b");
    CHECK(sent.n == 1 && !*sent.pass);
    CHECK_STR(str_c(sent.user), S("bob"));

    show("<form onsubmit='return false'><input id=o type=password><input id=p type=password><input "
         "id=q type=password><button id=b>Change</button></form>",
         SITE);
    click("o");
    type("old");
    click("p");
    type("newer");
    click("b");
    CHECK(sent.n && sent.s.fresh);
    CHECK_STR(str_c(sent.pass), S("newer"));
}

/**
 * Check that a script which sends the typed password, with no form and no button, is a sign-in,
 * however it writes the password, and that a request without it is none.
 * @return (void)
 */
static void t_carried(void) {
    static const struct {
        const char* send;
        int told;
    } of[] = {
        {"fetch('/in', {method: 'POST', body: 'u=bob&p=' + p.value})", 1},
        {"fetch('/in', {method: 'POST', body: JSON.stringify({p: p.value})})", 1},
        {"fetch('/in', {method: 'POST', body: new URLSearchParams({p: p.value})})", 1},
        {"fetch('/in?p=' + encodeURIComponent(p.value))", 1},
        {"var x = new XMLHttpRequest(); x.open('POST', '/in'); x.send(p.value)", 1},
        {"var x = new XMLHttpRequest(); x.open('POST', '/in', false); x.send(p.value)", 1},
        {"navigator.sendBeacon('/in', p.value)", 1},
        {"fetch('/in', {method: 'POST', body: 'u=bob'})", 0},
        {"fetch('data:,' + p.value)", 0},
    };

    char at[100], code[300];
    snprintf(at, sizeof at, "http://a.localhost:%d/login", srv_port);
    for (size_t i = 0; i < ARRAY_LEN(of); i++) {
        show("<div id=box><input id=u type=email><input id=p type=password></div>", at);
        snprintf(code, sizeof code,
                 "p.onchange = null; p.onkeydown = e => { if (e.key == 'Enter') { "
                 "e.preventDefault(); %s; setTimeout(() => box.remove(), 100) } }; 1",
                 of[i].send);
        js(code);
        click("u");
        type("bob");
        click("p");
        type("a \"b+c");
        CHECK(!sent.n);
        js("p.onkeydown({key: 'Enter', preventDefault: () => 0}); 1");
        CHECK(sent.n == of[i].told);
        if (!of[i].told)
            continue;
        CHECK_STR(str_c(sent.pass), S("a \"b+c"));
        CHECK_STR(str_c(sent.user), S("bob"));
        CHECK(result() == LOGIN_PASSED);
    }
    show("<input id=p type=password>", at);
    click("p");
    js("p.value = 'planted'; fetch('/in', {method: 'POST', body: p.value}); 1");
    CHECK(!sent.n);
}

/**
 * Run all of it.
 * @return (int)
 */
int main(void) {
    srv_start(routes);
    B = browser_new(&(BrowserConfig){0});
    t_plain();
    t_long();
    t_kinds();
    t_codes();
    t_seek();
    t_hidden();
    t_moves();
    t_origins();
    t_bare();
    t_frames();
    t_sent();
    t_script();
    t_carried();
    page_free(P);
    browser_free(B);
    TEST_DONE();
}
