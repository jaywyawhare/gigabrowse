#include "../../src/shell/pages_priv.h"
#include "../test.h"
#include "net.h"
#include <math.h>
#include <stdlib.h>
#include <unistd.h>

#define CHOSEN "(e=>e.querySelector('b').textContent)(dns.nextElementSibling)"
#define WORDS "document.body.textContent"

static Page* page;
static char dir[] = "/tmp/cbdnsXXXXXX";

/**
 * Build one of our own pages (PageHost.build_page).
 * @param ud (void*)
 * @param p (Page*)
 * @param d (Document*)
 * @param url (Str)
 * @param err (Str)
 * @return (bool)
 */
static bool build(void* ud, Page* p, Document* d, Str url, Str err) {
    return pages_build(&app.prof, p, d, url);
}

/**
 * Check the result of a script as text.
 * @param js (const char*)
 * @param want (const char*)
 * @return (void)
 */
static void eval(const char* js, const char* want) {
    Buf b = {0};
    page_eval(page, str_c(js), &b);
    CHECK_STR(buf_str(&b), str_c(want));
    buf_free(&b);
}

/**
 * Click the choice that has a name.
 * @param name (const char*)
 * @return (void)
 */
static void choose(const char* name) {
    Buf b = {0};
    buf_printf(&b,
               "void [...dns.nextElementSibling.querySelectorAll('a')]"
               ".find(e=>e.textContent=='%s').click()%c",
               name, 0);
    eval(b.p, "undefined");
    buf_free(&b);
    page_run(page, 1000);
}

/**
 * Write the address of a server and send it.
 * @param url (const char*)
 * @return (void)
 */
static void write_down(const char* url) {
    Buf b = {0};
    buf_printf(&b,
               "(f=>{f.value='%s';f.form.requestSubmit()})(document.querySelector('[name=dnsurl]"
               "'))%c",
               url, 0);
    eval(b.p, "undefined");
    buf_free(&b);
    page_run(page, 1000);
}

/**
 * Choose each kind of server and look at what the page says and the profile keeps.
 * @return (void)
 */
static void test_choices(void) {
    page_navigate(page, S("about:settings"));
    page_run(page, 3000);
    eval(CHOSEN, "Off");
    CHECK(!app.prof.set.dns[0]);
    eval(WORDS ".includes('the one your system uses')", "true");
    choose("Quad9");
    eval(CHOSEN, "Quad9");
    CHECK_STR(str_c(app.prof.set.dns), S("https://dns.quad9.net/dns-query"));
    eval(WORDS ".includes('Quad9: A foundation in Switzerland')", "true");
    choose("Another");
    eval(CHOSEN, "Another");
    CHECK_STR(str_c(app.prof.set.dns), S("https://dns.quad9.net/dns-query"));
    write_down("http://dns.example/<b>");
    eval("document.querySelector('[name=dnsurl]').value", "http://dns.example/<b>");
    eval(WORDS ".includes('No name server can be at this address')", "true");
    CHECK_STR(str_c(app.prof.set.dns), S("https://dns.quad9.net/dns-query"));
    write_down("https://dns.example/q{?dns}");
    eval(CHOSEN, "Another");
    eval(WORDS ".includes('The server is https://dns.example/q')", "true");
    CHECK_STR(str_c(app.prof.set.dns), S("https://dns.example/q{?dns}"));
}

/**
 * Check the names that the system is still asked for, and the pause for a network's sign-in.
 * @return (void)
 */
static void test_past_and_pause(void) {
    page_navigate(page, S("about:settings"));
    page_run(page, 3000);
    eval("(f=>{f.value='corp.example';f.form.requestSubmit()})(document.querySelector('[name="
         "dnspast]'))",
         "undefined");
    page_run(page, 1000);
    CHECK_STR(str_c(app.prof.set.dns_past), S("corp.example"));
    eval("document.querySelector('[name=dnspast]').value", "corp.example");
    Net* n = browser_net(app.b);
    CHECK(net_dns_hides(n, S("a.example")) && !net_dns_hides(n, S("git.corp.example")));
    dns_sign_in();
    CHECK(!net_dns_hides(n, S("a.example")));
    const f64 until = app.dns_until;
    CHECK(dns_turn(until - 1) == until && !net_dns_hides(n, S("a.example")));
    CHECK(dns_turn(until) == INFINITY && !app.dns_until);
    CHECK(net_dns_hides(n, S("a.example")));
}

/**
 * Open the profile again: the choice is still there, until it is taken back.
 * @return (void)
 */
static void test_kept(void) {
    bool busy;
    Profile again;
    profile_close(&app.prof);
    CHECK(profile_open(&app.prof, dir, &busy));
    CHECK_STR(str_c(app.prof.set.dns), S("https://dns.example/q{?dns}"));
    CHECK_STR(str_c(app.prof.set.dns_past), S("corp.example"));
    page_navigate(page, S("about:settings"));
    page_run(page, 3000);
    choose("Off");
    eval(CHOSEN, "Off");
    CHECK(!app.prof.set.dns[0]);
    profile_close(&app.prof);
    CHECK(profile_open(&app.prof, dir, &busy));
    CHECK(!app.prof.set.dns[0]);
    profile_open(&again, NULL, NULL);
    CHECK(!again.set.dns[0]);
    profile_close(&again);
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    bool busy;
    if (!mkdtemp(dir))
        return 1;
    CHECK(profile_open(&app.prof, dir, &busy));
    app.b = browser_new(&(BrowserConfig){0});
    page  = page_new(app.b, &(PageHost){.build_page = build}, 900, 700, 1);
    test_choices();
    test_past_and_pause();
    test_kept();
    page_free(page);
    browser_free(app.b);
    app.b = NULL;
    profile_close(&app.prof);
    char rm[64];
    snprintf(rm, sizeof rm, "rm -rf %s", dir);
    if (system(rm)) {
    }
    TEST_DONE();
}
