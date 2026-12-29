#include "../../src/shell/shell.h"
#include "kit/kit.h"

#define SITE "http://site.t.example:~port~"
#define FAR "http://far.t.example:~port~"
#define BIG 4800000
#define UNKNOWN "The proxy of your system is not known"

static int lines, made;

/**
 * Go to an address and check the title of what comes.
 * @param url (const char*)
 * @param title (const char*)
 * @return (void)
 */
static void leads(const char* url, const char* title) {
    go(url);
    expect("document.title", title);
}

/**
 * Start the browser with the proxy named on the command line, and begin to count.
 * @param scheme (const char*)
 * @param env (const char*) or NULL
 * @return (void)
 */
static void behind(const char* scheme, const char* env) {
    proxy_does(PROXY_CARRIES);
    browser_quit();
    browser_start((Start){.option = text("--proxy-server=%s://localhost:%d", scheme, proxy_port()),
                          .env    = env});
    lines = server_lines();
    made  = proxy_made();
}

/**
 * Check that all connections to the server were made by the proxy.
 * @param least (int) that many there were
 * @return (void)
 */
static void check_all_through(int least) {
    const int to = server_lines() - lines, by = proxy_made() - made;
    if (to != by || to < least)
        fail("%d connections have come to the server, the proxy made %d", to, by);
}

/**
 * Load a page with all kinds of things in it, from its own site and another one.
 * @param scheme (const char*)
 * @return (void)
 */
static void everything(const char* scheme) {
    behind(scheme, NULL);
    serve("/s.css", "text/css", "p { color: rgb(1, 2, 3) }");
    serve("/s.js", "text/javascript", "window.script = 1");
    serve("/w.js", "text/javascript",
          "fetch('/r?body=worker').then(r => r.text()).then(t => postMessage(t))");
    serve("/frame", "text/html", "<script>parent.postMessage('frame', '*')</script>");
    serve("/all", "text/html",
          "<title>x</title><link rel=preconnect href=" FAR "><link rel=stylesheet href=" FAR
          "/s.css><script src=" FAR "/s.js></script><p>text</p><script>window.got = {};"
          "onmessage = e => got[e.data] = 1;"
          "new Worker('/w.js').onmessage = e => got[e.data] = 1;"
          "fetch('/r?body=fetched').then(r => r.text()).then(t => got[t] = 1);"
          "navigator.sendBeacon('/beacon', 'b');"
          "const s = new WebSocket('ws://sock.t.example:~port~/ws/echo');"
          "s.onopen = () => s.send('echo'); s.onmessage = e => got[e.data] = 1;"
          "</script><iframe src=" FAR "/frame></iframe>");
    go(SITE "/all");
    expect("Object.keys(got).sort().join()", "echo,fetched,frame,worker");
    expect("window.script + getComputedStyle(document.querySelector('p')).color", "1rgb(1, 2, 3)");
    check_all_through(3);
}

/**
 * The same through a proxy of HTTP.
 * @return (void)
 */
static void by_http(void) { everything("http"); }

/**
 * And of SOCKS.
 * @return (void)
 */
static void by_socks(void) { everything("socks5"); }

/**
 * HTTPS, with HTTP/2 through the tunnel.
 * @return (void)
 */
static void encrypted(void) {
    behind("http", NULL);
    serve("/s", "text/html", "safe");
    go(text("https://site.t.example:%s/s", strrchr(text("~s~"), ':') + 1));
    expect("document.body.innerText.trim()", "safe");
    see("security=1");
    expect("performance.getEntriesByType('navigation')[0].nextHopProtocol", "h2");
    CHECK(has(proxy_asked_for(), "site.t.example:"));
    check_all_through(1);
}

/**
 * Serve a large file, from where and as far as it is asked for.
 * @param x (Exchange*)
 * @return (void)
 */
static void large(Exchange* x) {
    const Str range = headers_get(&x->in, S("range"));
    int from = 0, to = BIG - 1;
    buf_puts(&x->head, S("Content-Type: application/x-thing\r\nETag: \"v1\"\r\n"
                         "Accept-Ranges: bytes\r\n"));
    if (str_starts(range, S("bytes="))) {
        const char* dash = memchr(range.p, '-', range.n);
        from             = atoi(range.p + 6);
        to        = dash && dash + 1 < range.p + range.n ? MIN(atoi(dash + 1), BIG - 1) : BIG - 1;
        x->status = 206;
        buf_printf(&x->head, "Content-Range: bytes %d-%d/%d\r\n", from, to, BIG);
    }
    x->slow = 1;
    for (int i = from; i <= to; i++)
        buf_putc(&x->out, (char)(i * 7 % 251));
}

/**
 * A download in several parts at once.
 * @return (void)
 */
static void download(void) {
    behind("socks5", NULL);
    serve_with("/large", large);
    leave(SITE "/large");
    see(text(" state=%d ", DL_DONE));
    Buf b = {0};
    file_read(text("~dir~/home/Downloads/large"), &b);
    CHECK(b.n == BIG);
    for (size_t i = 0; i < b.n; i++)
        if (b.p[i] != (char)(i * 7 % 251))
            fail("byte %zu is wrong", i);
    buf_free(&b);
    CHECK(hits("/large") > 1);
    check_all_through(2);
}

/**
 * A proxy that is gone or says nothing: a page says so, and the server hears of nobody.
 * @return (void)
 */
static void gone(void) {
    browser_quit();
    browser_start((Start){
        .option = text("--proxy-server=http://localhost:%s", strrchr(text("~closed~"), ':') + 1)});
    lines = server_lines();
    made  = proxy_made();
    leads(SITE "/r?body=no", "The proxy does not answer");
    leads(text("https://site.t.example:%s/s", strrchr(text("~s~"), ':') + 1),
          "The proxy does not answer");
    check_all_through(0);
    CHECK(server_lines() == lines);
    leads("~h~/r?body=<title>here</title>", "here");
}

/**
 * The user chooses one in the settings: it holds from then on, for private windows and after a
 * restart too, and one that is none is not taken.
 * @return (void)
 */
static void chosen(void) {
    proxy_does(PROXY_CARRIES);
    browser_quit();
    browser_start((Start){0});
    go("about:settings#proxy");
    js("document.querySelector('#proxy + .set a:last-child').click()");
    expect("document.querySelector('[name=proxyurl]').value", "");
    js("(f => { f.value = 'http://a/b'; f.form.requestSubmit() })"
       "(document.querySelector('[name=proxyurl]'))");
    expect("document.body.innerText.includes('No proxy can be at this address')", "true");
    js(text("(f => { f.value = 'socks5://127.0.0.1:%d'; f.form.requestSubmit() })"
            "(document.querySelector('[name=proxyurl]'))",
            proxy_port()));
    expect("document.body.innerText.includes('Everything that the browser loads goes through')",
           "true");
    lines = server_lines();
    made  = proxy_made();
    leads(SITE "/r?body=<title>one</title>", "one");
    command(CMD_NEW_PRIVATE);
    see("private\n");
    leads(FAR "/r?body=<title>two</title>", "two");
    check_all_through(2);
    command(CMD_CLOSE_WINDOW);
    browser_quit();
    browser_start((Start){0});
    leads(SITE "/r?body=<title>three</title>", "three");
    check_all_through(3);
    spoil();
}

/**
 * A proxy that wants a login: the user is asked, again after a wrong one, and the one that has
 * worked is offered to be saved.
 * @return (void)
 */
static void login(void) {
    behind("http", NULL);
    proxy_does(PROXY_WANTS_NAME);
    leave(SITE "/r?body=<title>in</title>");
    see("ask login");
    ask("field me");
    ask("field wrong");
    answer("login", "Your connections go through this proxy", "Log In");
    see("It did not take the last ones");
    ask("field me");
    ask("field a b:c");
    answer("login", "It did not take the last ones", "Log In");
    expect("document.title", "in");
    answer("confirm", "It is kept with your other passwords", "OK");
    check_all_through(1);
    leads(
        text("https://site.t.example:%s/r?body=<title>safe</title>", strrchr(text("~s~"), ':') + 1),
        "safe");
    check_all_through(2);
    proxy_does(PROXY_CARRIES);
    spoil();
}

/**
 * Cancel leaves the page that says why.
 * @return (void)
 */
static void login_not(void) {
    behind("http", NULL);
    proxy_does(PROXY_WANTS_NAME);
    leave(SITE "/r?body=<title>in</title>");
    answer("login", "Your connections go through this proxy", "Cancel");
    expect("document.title", "The proxy asks for a password");
    check_all_through(0);
    proxy_does(PROXY_CARRIES);
}

/**
 * A login from the environment, for runs that nobody watches.
 * @return (void)
 */
static void login_env(void) {
    behind("socks5", "BROWSER_PROXY_LOGIN=me:a b:c");
    proxy_does(PROXY_WANTS_NAME);
    leads(FAR "/r?body=<title>by itself</title>", "by itself");
    check_all_through(1);
    proxy_does(PROXY_CARRIES);
}

/**
 * Start the browser on a system that has a proxy, and begin to count.
 * @param proxy (const char*) the address of its script, or "unknown"
 * @return (void)
 */
static void on_system(const char* proxy) {
    proxy_does(PROXY_CARRIES);
    browser_quit();
    browser_start((Start){.env = text("BROWSER_SYSTEM_PROXY=%s", proxy)});
    lines = server_lines();
    made  = proxy_made();
}

/**
 * A proxy that is not known stops everything, and the page leads to where one can be named.
 * @return (void)
 */
static void unknown(void) {
    on_system("unknown");
    leads(SITE "/r?body=no", UNKNOWN);
    leads(text("https://site.t.example:%s/s", strrchr(text("~s~"), ':') + 1), UNKNOWN);
    leads("~h~/r?body=<title>here</title>", "here");
    lines = server_lines();
    go(SITE "/r?body=no");
    click("a[href='about:settings#proxy']");
    expect("document.title", "Settings");
    expect("document.body.innerText.includes('so it connects to no site')", "true");
    CHECK(server_lines() == lines);
    made = proxy_made();
    js("document.querySelector('#proxy + .set a:last-child').click()");
    js(text("(f => { f.value = 'http://127.0.0.1:%d'; f.form.requestSubmit() })"
            "(document.querySelector('[name=proxyurl]'))",
            proxy_port()));
    expect("document.body.innerText.includes('Everything that the browser loads goes through')",
           "true");
    leads(SITE "/r?body=<title>through</title>", "through");
    check_all_through(1);
    spoil();
}

/**
 * The button to go without one counts for all windows and after a restart, and only the user has
 * it.
 * @return (void)
 */
static void unknown_without(void) {
    on_system("unknown");
    go("~h~/r?body=<title>page</title><a id=a href='about:trouble?direct'>x</a>");
    js("document.querySelector('#a').click()");
    leads("http://nobody.invalid/", UNKNOWN);
    click("a[href='about:trouble?direct']");
    expect("document.title", "Server not found");
    command(CMD_NEW_PRIVATE);
    see("private\n");
    leads("http://nobody.invalid/", "Server not found");
    command(CMD_CLOSE_WINDOW);
    browser_quit();
    browser_start((Start){.env = "BROWSER_SYSTEM_PROXY=unknown"});
    leads("http://nobody.invalid/", "Server not found");
    go("about:settings#proxy");
    expect("document.body.innerText.includes('whatever your system says')", "true");
    spoil();
}

/**
 * A private window is stopped as well, and its button works.
 * @return (void)
 */
static void unknown_private(void) {
    on_system("unknown");
    command(CMD_NEW_PRIVATE);
    see("private\n");
    leads(SITE "/r?body=no", UNKNOWN);
    CHECK(server_lines() == lines);
    expect("document.querySelectorAll('a[href^=\"about:settings\"]').length", "0");
    leads("http://nobody.invalid/", UNKNOWN);
    click("a[href='about:trouble?direct']");
    expect("document.title", "Server not found");
    spoil();
}

/**
 * A script says for each site what it goes through, in private windows too, and the settings tell
 * of it.
 * @return (void)
 */
static void by_script(void) {
    serve("/pac", "application/x-ns-proxy-autoconfig",
          text("function FindProxyForURL(url, host) {"
               "if (dnsDomainIs(host, '.t.example')) return 'PROXY 127.0.0.1:1; PROXY "
               "127.0.0.1:%d';"
               "if (host == 'loop.example') for (;;) ;"
               "return host == 'nobody.invalid' ? 'DIRECT' : 'QUIC 127.0.0.1:1; DIRECT' }",
               proxy_port()));
    on_system("~h~/pac");
    leads(SITE "/r?body=<title>one</title>", "one");
    CHECK(proxy_made() > made && has(proxy_asked_for(), "site.t.example:"));
    leads("http://nobody.invalid/", "Server not found");
    leads("http://odd.example/", UNKNOWN);
    leads("http://loop.example/", UNKNOWN);
    command(CMD_NEW_PRIVATE);
    see("private\n");
    made = proxy_made();
    leads(FAR "/r?body=<title>two</title>", "two");
    CHECK(proxy_made() > made);
    command(CMD_CLOSE_WINDOW);
    go("about:settings#proxy");
    expect("document.body.innerText.includes('asks it for each site')", "true");
    spoil();
}

/**
 * A script that is not there stops everything.
 * @return (void)
 */
static void no_script(void) {
    on_system("~h~/r?status=404");
    leads(SITE "/r?body=no", UNKNOWN);
    go("about:settings#proxy");
    expect("document.body.innerText.includes('so it connects to no site')", "true");
    spoil();
}

static const Case cases[] = {
    RUN("a script names it", by_script),
    RUN("a script that is not there", no_script),
    RUN("a proxy that is not known", unknown),
    RUN("no proxy although one is wanted", unknown_without),
    RUN("one that is not known, private", unknown_private),
    RUN("everything by http", by_http),
    RUN("everything by socks", by_socks),
    RUN("https and http/2", encrypted),
    RUN("a download in parts", download),
    RUN("a proxy that is gone", gone),
    RUN("chosen in the settings", chosen),
    RUN("a login", login),
    RUN("no login", login_not),
    RUN("a login from the environment", login_env),
};

SUITE_MAIN("proxy", cases)
