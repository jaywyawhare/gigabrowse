#include "net.h"
#include "pages_priv.h"
#include <math.h>
#include <stdio.h>
#include "window_priv.h"
#include <stdlib.h>

#define PART "dns"

enum { OFF, KNOWN, OTHER = 100 };

enum { SIGN_IN_MS = 10 * 60 * 1000 };

static bool typing;
static bool bad;
static char typed[256];

/**
 * Tell a browser whom to ask for names: nobody but the system while a network is signed in to.
 * @param b (Browser*) with a Net
 * @return (void)
 */
void dns_apply_to(Browser* b) {
    net_set_dns_past(browser_net(b), str_c(app.prof.set.dns_past));
    net_set_dns(browser_net(b), app.dns_until ? S("") : str_c(app.prof.set.dns));
}

/**
 * Tell all browsers of the App at work whom to ask from now on.
 * @return (void)
 */
void dns_apply(void) {
    for (size_t i = 0; i <= app.jars.n; i++) {
        Browser* b = i ? app.jars.p[i - 1].b : app.b;
        if (b && browser_net(b))
            dns_apply_to(b);
    }
}

/**
 * Ask the system for names for a while, as the sign-in page of a hotel or cafe needs: before that
 * no name server outside can be reached.
 * @return (void)
 */
void dns_sign_in(void) {
    app.dns_until = now_ms() + SIGN_IN_MS;
    dns_apply();
    plat_wake();
}

/**
 * Go back to the chosen name server once the time for a sign-in is over.
 * @param now (f64) now_ms
 * @return (f64) when to call again
 */
f64 dns_turn(f64 now) {
    if (!app.dns_until)
        return INFINITY;
    if (now < app.dns_until)
        return app.dns_until;
    app.dns_until = 0;
    dns_apply();
    if (app_front())
        win_toast(app_front(), "Encrypted DNS is on again", 0);
    return INFINITY;
}

/**
 * Take over a choice, if it is one.
 * @param p (Profile*)
 * @param url (Str) empty for the system
 * @return (void)
 */
static void use(Profile* p, Str url) {
    if (url.n >= sizeof p->set.dns)
        return;
    snprintf(p->set.dns, sizeof p->set.dns, STR_FMT, STR_ARG(url));
    app.dns_until = 0;
    dns_apply();
}

/**
 * Do what the address of the settings page asks for.
 * @param p (Profile*)
 * @param q (const Query*)
 * @return (void)
 */
void dns_action(Profile* p, const Query* q) {
    Str v = query_get(q, "dns"), url = str_trim(query_get(q, "dnsurl"));
    int n          = v.n ? atoi(v.p) : -1;
    typing         = n == OTHER;
    bad            = false;
    const Str past = query_get(q, "dnspast");
    if (past.p && past.n < sizeof p->set.dns_past) {
        snprintf(p->set.dns_past, sizeof p->set.dns_past, STR_FMT, STR_ARG(past));
        dns_apply();
    }
    if (url.n) {
        bool ok = url.n < sizeof p->set.dns && net_dns_url_ok(url);
        snprintf(typed, sizeof typed, STR_FMT, STR_ARG(url));
        bad = typing = !ok;
        if (ok)
            use(p, url);
    } else if (n == OFF)
        use(p, S(""));
    else if (n >= KNOWN && net_dns_known((size_t)(n - KNOWN)))
        use(p, str_c(net_dns_known((size_t)(n - KNOWN))->url));
}

/**
 * Append the field for the address of another server.
 * @param o (Doc*)
 * @return (void)
 */
static void put_field(Doc* o) {
    Element* f = add(o->main, T_form, NULL);
    el_set(f, A_action, S("about:settings"));
    act_form(f);
    Element* in = add(f, T_input, NULL);
    el_set(in, A_name, S("dnsurl"));
    el_set(in, ATOM("aria-label"), tr_text(S("Address of the name server")));
    el_set(in, A_placeholder, S("https://dns.example/dns-query"));
    el_set(in, A_autocomplete, S("off"));
    el_set(in, ATOM("spellcheck"), S("false"));
    el_set(in, A_value, str_c(bad ? typed : ""));
    say(o->main, T_p, "sub",
        bad ? S("No name server can be at this address: it has to begin with https://, without a "
                "password, and some ports are not allowed. Nothing was changed.")
            : S("Write its address as its operator gives it, and press Return."));
}

/**
 * Append the field for the names that the system is asked for all the same.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
static void put_past(Profile* p, Doc* o) {
    Element* f = add(o->main, T_form, NULL);
    el_set(f, A_action, S("about:settings"));
    act_form(f);
    Element* in = add(f, T_input, NULL);
    el_set(in, A_name, S("dnspast"));
    el_set(in, ATOM("aria-label"), tr_text(S("Names that your system looks up")));
    el_set(in, A_autocomplete, S("off"));
    el_set(in, ATOM("spellcheck"), S("false"));
    el_set(in, A_value, str_c(p->set.dns_past));
    say(o->main, T_p, "sub",
        S("Private names of a company or a VPN, with commas between; each counts for the names "
          "below it too. These are looked up by your system. Press Return to keep them."));
}

/**
 * Build the part of the settings about looking up names.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
void dns_settings(Profile* p, Doc* o) {
    const NetDns *d, *chosen = NULL;
    Str url = str_c(p->set.dns);
    Buf b   = {0};
    el_set(say(o->main, T_h2, NULL, S("Encrypted DNS")), A_id, S(PART));
    Element* s = setting(o, "Ask for the addresses of sites");
    choice_at(s, PART, "dns", OFF, !url.n && !typing, "Off");
    for (size_t i = 0; (d = net_dns_known(i)); i++) {
        bool on = str_eq(url, str_c(d->url));
        choice_at(s, PART, "dns", KNOWN + (int)i, on && !typing, d->name);
        chosen = on ? d : chosen;
    }
    choice_at(s, PART, "dns", OTHER, typing || (url.n && !chosen), "Another");
    if (typing)
        put_field(o);
    if (!url.n)
        buf_puts(
            &b,
            tr_text(S("Before a site opens, its name is sent to a name server, which knows the "
                      "address. Now that is the one your system uses, mostly your internet "
                      "provider\xE2\x80\x99s, and mostly without encryption: whoever runs the "
                      "network can read which sites you open. When you choose a server here, the "
                      "questions go there encrypted, and that server reads them instead.")));
    else {
        if (chosen)
            buf_printf(&b, "%s: %s ", chosen->name, chosen->about);
        else
            buf_printf(&b, tr("The server is " STR_FMT ". "), STR_ARG(url));
        buf_puts(
            &b,
            tr_text(S("It sees the names of the sites you open, and your IP address. Your network "
                      "does not, and where a site offers it, its name is hidden from the first "
                      "connection on as well. Names in your own network still go through the "
                      "system. If the server does not answer, sites do not open: the browser "
                      "never goes back to the system by itself.")));
    }
    say(o->main, T_p, "dim sub", buf_str(&b));
    if (url.n)
        put_past(p, o);
    buf_free(&b);
    typing = bad = false;
}
