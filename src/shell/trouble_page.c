#include "trouble.h"
#include "net.h"
#include "os.h"
#include "pages_priv.h"
#include "window_priv.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>

#define CHECK_LINK "about:trouble?check"
#define DIRECT_LINK "about:trouble?direct"
#define PROXY_LINK "about:settings#proxy"
#define DNS_LINK "about:settings#dns"
#define SIGN_IN_LINK "about:trouble?signin"
#define NAME_SILENT_ERR "dns: the encrypted name server did not answer"
#define ASK_MS 15000.
#define LOOK_MS 50.

static const CRule looks[] = {
    R(SEL(CLASS("found")), D(margin, PX(4), PX(0), PX(24)), D(padding, PX(16), PX(18)),
      D(border_radius, PX(10)), D(background_color, LD(0xf4f4f6, 0x27272a))),
    R(SEL(CLASS("found"), IS_(empty)), D(display, KW(none))),
    R(SEL(CLASS("step")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(10)),
      D(font_size, PX(13)), D(padding, PX(2), PX(0))),
    R(SEL(CLASS("step"), CHILD, CLASS("sub")), D(margin_inline_start, KW(auto))),
    R(SEL(CLASS("good")), D(color, LD(0x1e7d34, 0x5fd07a))),
    R(SEL(CLASS("bad")), D(color, LD(0xb3261e, 0xff8a80))),
    R(SEL(CLASS("cause")), D(font_size, PX(15)), D(font_weight, NUM(600)),
      D(margin, PX(14), PX(0), PX(4))),
    R(SEL(CLASS("found"), CHILD, TAG(p), IS_(last_child)), D(margin_bottom, PX(0))),
    R(SEL(CLASS("found"), CHILD, CLASS("buttons")), D(margin, PX(14), PX(0), PX(0))),
    R(SEL(CLASS("goal")), D(color, GREY), D(overflow_wrap, KW(anywhere)), D(margin_top, PX(-12))),
};

typedef struct Lookup {
    char host[256], other[264];
    NameFound found, other_found;
    atomic_int over;
    atomic_bool known;
} Lookup;

typedef enum { AT_NAME, AT_SITE, AT_PLAIN, AT_END } Stage;

static struct {
    App* of;
    int tab;
    u32 doc;
    Url url;
    Stage stage;
    Findings f;
    Lookup* lookup;
    char other[264];
    NetRequest* req;
    bool replied;
    f64 until;
} g_check;

static char* g_beyond;

/**
 * Look a name up the way the system does.
 * @param host (const char*)
 * @return (NameFound)
 */
static NameFound look_up(const char* host) {
    OsAddr a[8];
    size_t n = 0;
    switch (os_lookup(host, a, ARRAY_LEN(a), &n)) {
    case OS_LOOKUP_AGAIN:
        return NAME_SILENT;
    case OS_LOOKUP_NONE:
        return NAME_NONE;
    default:
        break;
    }
    for (size_t i = 0; i < n; i++) {
        static const u8 none[16];
        const bool v6 = a[i].v6;
        if (v6 ? memcmp(a[i].ip, none, 15) != 0 || a[i].ip[15] > 1
               : a[i].ip[0] != 127 && memcmp(a[i].ip, none, 4) != 0)
            return NAME_FOUND;
    }
    return n ? NAME_NOWHERE : NAME_NONE;
}

/**
 * Let go of a look-up.
 * @param l (Lookup*) or NULL
 * @return (void)
 */
static void lookup_leave(Lookup* l) {
    if (l && atomic_fetch_add(&l->over, 1) == 1)
        free(l);
}

/**
 * Thread: look up the name of a site, and if there is none, the one with or without www.
 * @param ud (void*) Lookup
 * @return (void*) NULL
 */
static void* lookup_run(void* ud) {
    Lookup* l = ud;
    l->found  = look_up(l->host);
    if (l->found == NAME_NONE && l->other[0])
        l->other_found = look_up(l->other);
    atomic_store(&l->known, true);
    plat_wake();
    lookup_leave(l);
    return NULL;
}

/**
 * Begin to look up the name of the site, if the system may be asked for it.
 * @param net (Net*)
 * @return (bool) false when it is not
 */
static bool lookup_begin(Net* net) {
    const Str host = g_check.url.host, site = psl_registrable_domain(host);
    char name[256];
    snprintf(name, sizeof name, STR_FMT, STR_ARG(host));
    if (!site.n || host.n >= sizeof name || net_dns_hides(net, host))
        return false;
    Lookup* l = xcalloc(1, sizeof *l);
    snprintf(l->host, sizeof l->host, "%s", name);
    if (str_starts(host, S("www.")))
        snprintf(l->other, sizeof l->other, "%s", name + 4);
    else if (host.n == site.n)
        snprintf(l->other, sizeof l->other, "www.%s", name);
    g_check.lookup = l;
    if (os_thread(lookup_run, l, 0))
        return true;
    free(l);
    g_check.lookup = NULL;
    return false;
}

/**
 * The site answers: note its clock, and where it sends visitors who come without encryption.
 * @param ud (void*)
 * @param r (const NetResponse*)
 * @return (void)
 */
static void on_headers(void* ud, const NetResponse* r) {
    Url to;
    UNUSED(ud);
    if (g_check.stage == AT_SITE) {
        g_check.f.answered = true;
        return;
    }
    g_check.f.plain = true;
    const f64 date  = http_date(headers_get(&r->raw_headers, S("date")));
    if (!isnan(date))
        g_check.f.theirs = date;
    const Str go = headers_get(&r->raw_headers, S("location"));
    if (!go.n || !url_parse(go, &g_check.url, &to))
        return;
    if (!url_near(&to, &g_check.url) && to.host.n < sizeof g_check.f.away)
        snprintf(g_check.f.away, sizeof g_check.f.away, STR_FMT, STR_ARG(to.host));
    url_free(&to);
}

/**
 * The request is over.
 * @param ud (void*)
 * @param err (const char*) or NULL
 * @return (void)
 */
static void on_done(void* ud, const char* err) {
    UNUSED(ud);
    if (g_check.stage == AT_SITE && err && !g_check.f.answered)
        snprintf(g_check.f.error, sizeof g_check.f.error, "%s", err);
    g_check.req     = NULL;
    g_check.replied = true;
    plat_wake();
}

/**
 * Ask the site for its first page, without cookies, and go no further.
 * @param net (Net*)
 * @param stage (Stage) AT_SITE, or AT_PLAIN for http
 * @return (void)
 */
static void ask(Net* net, Stage stage) {
    Buf url         = {0};
    const Url* u    = &g_check.url;
    g_check.stage   = stage;
    g_check.replied = false;
    g_check.until   = now_ms() + ASK_MS;
    buf_printf(&url, "%s://" STR_FMT, g_check.f.secure && stage == AT_SITE ? "https" : "http",
               STR_ARG(u->host));
    if (u->port >= 0)
        buf_printf(&url, ":%d", u->port);
    buf_putc(&url, '/');
    const NetFetch f      = {.method   = S("HEAD"),
                             .url      = buf_str(&url),
                             .mode     = MODE_CORS,
                             .cred     = CRED_OMIT,
                             .redirect = REDIR_MANUAL,
                             .cache    = CACHE_NO_STORE};
    const NetCallbacks cb = {.headers = on_headers, .done = on_done};
    NetRequest* r         = net_fetch(net, &f, &cb);
    if (!g_check.replied)
        g_check.req = r;
    buf_free(&url);
}

/**
 * Return the last day that this program can have been built before: no clock that is right shows
 * an earlier one.
 * @return (f64) wall_ms
 */
static f64 built_at(void) {
    const char* day = __DATE__;
    char date[40];
    snprintf(date, sizeof date, "Mon, %c%c %.3s %.4s 00:00:00 GMT", day[4] == ' ' ? '0' : day[4],
             day[5], day, day + 7);
    const f64 when = http_date(str_c(date));
    return isnan(when) ? 0 : when - 864e5;
}

/**
 * Append a step with how it went.
 * @param box (Element*)
 * @param label (const char*)
 * @param done (bool) false: it is not known yet, or was not reached
 * @param good (bool)
 * @return (void)
 */
static void put_step(Element* box, const char* label, bool done, bool good) {
    const bool waits = !done && g_check.stage != AT_END;
    Element* row     = add(box, T_div, "step");
    glyph(add(row, T_span, done ? good ? "good" : "bad" : "dim"),
          done ? good ? IC_CHECK : IC_CLOSE : IC_MINUS, 14);
    say(row, T_span, NULL, str_c(label));
    say(row, T_span, "sub",
        done    ? good ? S("Works") : S("Does not work")
        : waits ? S("Checking\xE2\x80\xA6")
                : S("Not checked"));
}

/**
 * Append the steps as far as they are known.
 * @param box (Element*)
 * @return (void)
 */
static void put_steps(Element* box) {
    const Findings* f = &g_check.f;
    const Cause c     = g_check.stage == AT_END ? trouble_cause(f) : CAUSE_OTHER;
    const bool asked  = g_check.stage >= AT_SITE && (g_check.stage > AT_SITE || g_check.replied);
    const bool no_net = !f->up && !f->inside;
    const bool lost   = c == CAUSE_NAME_SERVER || c == CAUSE_NO_NAME || c == CAUSE_FILTER;
    const bool tls    = asked && str_starts(str_c(f->error), S("tls: "));
    put_step(box, "Network", true, !no_net);
    if (c == CAUSE_PROXY || c == CAUSE_PROXY_LOST) {
        put_step(box, "Proxy", true, c == CAUSE_PROXY_LOST);
        put_step(box, "Server", c == CAUSE_PROXY_LOST, false);
        return;
    }
    if (!host_near(g_check.url.host) && psl_registrable_domain(g_check.url.host).n)
        put_step(box, "Name of the site", lost || f->name || asked, !lost && f->name <= NAME_FOUND);
    put_step(box, "Server", asked && !lost && !no_net, f->answered || tls);
    if (f->secure)
        put_step(box, "Encryption", f->answered || tls, f->answered);
}

typedef struct Advice {
    const char *title, *text;
} Advice;

/**
 * Return the texts about a cause.
 * @param c (Cause)
 * @return (const Advice*)
 */
static const Advice* advice_of(Cause c) {
    static const Advice all[] = {
        [CAUSE_OFFLINE]    = {"This computer is in no network",
                              "Turn on Wi-Fi or plug in a cable, then try again."},
        [CAUSE_PROXY]      = {"The proxy does not answer",
                              "Your connections go through a proxy, and it cannot be reached or "
                              "does not work. Nothing was sent past it. Check the settings for the "
                              "proxy, or your connection."},
        [CAUSE_PROXY_LOST] = {"The proxy found no server",
                              "Your connections go through a proxy, and it could not connect to "
                              "this site. Check the spelling, or try again in a moment."},
        [CAUSE_NAME_SERVER]  = {"The name server does not answer",
                                "It finds the addresses of all sites, so probably no site opens. "
                                "The internet connection may be down: restarting the router helps "
                                "most often."},
        [CAUSE_FILTER]       = {"A filter blocks this site",
                                "Its name was given an address that leads nowhere. Filters against "
                                "ads do that, on this computer or in the network. Allow the name "
                                "there if you want the site."},
        [CAUSE_NO_NAME]      = {"There is no site with this name",
                                "The network works, and the name server knows no such name. Check "
                                "the spelling. The site may also have been given up."},
        [CAUSE_FINE]         = {"The site answers now", "Try again."},
        [CAUSE_CLOCK]        = {"The clock of this computer is wrong",
                                "Certificates count only for a time, so the right date is needed. "
                                "Have the date and time set automatically in the settings of the "
                                "system."},
        [CAUSE_AWAY]         = {"The address leads somewhere else",
                                "Without encryption it leads to %s. That can be the new address of "
                                "the site, or the page on which this network wants you to sign in, "
                                "as in hotels and trains."},
        [CAUSE_PLAIN_ONLY]   = {"The site works only without encryption",
                                "Others in the network can read and change such pages. Enter "
                                "nothing there that is private."},
        [CAUSE_CERT_TIME]    = {"The certificate of the site is out of date",
                                "The clock of this computer seems right. Only the operator of the "
                                "site can renew the certificate; until then, wait."},
        [CAUSE_CERT_NAME]    = {"The certificate is for another site",
                                "The server at this address belongs to a different name. Check the "
                                "spelling; otherwise the site is set up incorrectly."},
        [CAUSE_CERT_UNKNOWN] = {"Nobody trusted vouches for the site",
                                "The site may have made its certificate itself. If many sites fail "
                                "like this, a program on this computer or somebody in the network "
                                "reads along."},
        [CAUSE_NO_CIPHER] = {"The encryption of the site does not work",
                             "The server answers, but not in a way that this browser accepts. It "
                             "may be out of date. Only its operator can change that."},
        [CAUSE_REFUSED]   = {"No web server runs there",
                             "The computer behind the address answers and refuses the connection. "
                             "Your network is fine. The site may be back later."},
        [CAUSE_SILENT] = {"The server does not answer",
                          "Your network is there and the address is known. The site may be down, "
                          "or a firewall stands in the way. If other sites fail too, it is your "
                          "internet connection."},
        [CAUSE_OTHER]  = {"No cause was found",
                          "The server was reached and gave no proper answer. Trying again later "
                          "may help."},
    };
    return &all[c];
}

/**
 * Append a button that opens an address made of a scheme and a host.
 * @param buttons (Element*)
 * @param cls (const char*)
 * @param scheme (const char*)
 * @param host (const char*)
 * @return (void)
 */
static void put_way(Element* buttons, const char* cls, const char* scheme, const char* host) {
    Buf url = {0}, label = {0};
    buf_printf(&url, "%s://%s/", scheme, host);
    buf_printf(&label, tr("Go to " STR_FMT), STR_ARG(str_c(host)));
    link_to(buttons, cls, buf_str(&url), buf_str(&label));
    buf_free(&url);
    buf_free(&label);
}

/**
 * Append the two clocks that differ.
 * @param box (Element*)
 * @return (void)
 */
static void put_clocks(Element* box) {
    const f64 when[2] = {g_check.f.now, g_check.f.theirs};
    char day[2][64];
    Buf b = {0};
    for (int i = 0; i < 2; i++) {
        struct tm t;
        os_local_time((time_t)(when[i] / 1000), &t);
        words_time(day[i], sizeof day[i], "%e %B %Y", &t);
    }
    buf_printf(&b, tr("Here it is %s, at the site %s."), day[0] + (day[0][0] == ' '),
               day[1] + (day[1][0] == ' '));
    say(box, T_p, NULL, buf_str(&b));
    buf_free(&b);
}

/**
 * Append what was found and what to do.
 * @param box (Element*)
 * @return (void)
 */
static void put_cause(Element* box) {
    const Findings* f = &g_check.f;
    const Cause c     = trouble_cause(f);
    const Advice* a   = advice_of(c);
    Buf b             = {0};
    say(box, T_p, "cause", str_c(a->title));
    if (c == CAUSE_CLOCK && f->theirs > 0)
        put_clocks(box);
    if (c == CAUSE_AWAY) {
        buf_printf(&b, tr(a->text), f->away);
        say(box, T_p, NULL, buf_str(&b));
    } else
        say(box, T_p, NULL, str_c(a->text));
    Element* buttons = add(box, T_p, "buttons");
    b.n              = 0;
    buf_printf(&b, STR_FMT, STR_ARG(g_check.url.host));
    buf_putc(&b, 0);
    if (c == CAUSE_NO_NAME && g_check.other[0])
        put_way(buttons, "btn", "https", g_check.other);
    if (c == CAUSE_AWAY)
        put_way(buttons, "btn", "http", b.p);
    if (c == CAUSE_NAME_SERVER && app.prof.set.dns[0] && !app.prof.incognito)
        link_to(buttons, "btn", S(DNS_LINK), S("Encrypted DNS"));
    link_to(buttons, "btn alt", S(CHECK_LINK), S("Check Again"));
    buf_free(&b);
}

/**
 * Show in the error page how far the checks are.
 * @param t (Tab*)
 * @return (void)
 */
static void show(Tab* t) {
    Element* m   = page_main(tab_web_page(t));
    Element* box = m ? part_of(m, "found") : NULL;
    if (!box)
        return;
    while (box->n.first)
        node_remove(box->n.first);
    put_steps(box);
    if (g_check.stage == AT_END)
        put_cause(box);
}

/**
 * End the checks, wherever they are.
 * @return (void)
 */
static void check_end(void) {
    if (g_check.req)
        net_cancel(g_check.req);
    lookup_leave(g_check.lookup);
    url_free(&g_check.url);
    memset(&g_check, 0, sizeof g_check);
}

/**
 * Go on when a step is over.
 * @param net (Net*)
 * @return (bool) something is new
 */
static bool step(Net* net) {
    Findings* f = &g_check.f;
    if (g_check.stage == AT_NAME) {
        Lookup* l = g_check.lookup;
        if (l && !atomic_load(&l->known))
            return false;
        if (l) {
            f->name = l->found;
            if (l->other_found == NAME_FOUND)
                snprintf(g_check.other, sizeof g_check.other, "%s", l->other);
        }
        lookup_leave(l);
        g_check.lookup = NULL;
        if (f->name > NAME_FOUND || (!f->up && !f->inside))
            g_check.stage = AT_END;
        else
            ask(net, AT_SITE);
        return true;
    }
    if (!g_check.replied && now_ms() < g_check.until)
        return false;
    if (g_check.req) {
        net_cancel(g_check.req);
        g_check.req = NULL;
        if (g_check.stage == AT_SITE && !f->answered)
            snprintf(f->error, sizeof f->error, "timeout: silent");
    }
    const bool lost = str_starts(str_c(f->error), S("dns: "));
    if (g_check.stage == AT_SITE && f->secure && !f->answered && !lost && g_check.url.port < 0)
        ask(net, AT_PLAIN);
    else
        g_check.stage = AT_END;
    return true;
}

/**
 * Look after the checks.
 * @param now (f64)
 * @return (f64) when to call again
 */
f64 trouble_pump(f64 now) {
    if (g_check.of != app_now || g_check.stage == AT_END)
        return INFINITY;
    Tab* t  = tab_with_id(g_check.tab);
    Page* p = t ? tab_web_page(t) : NULL;
    if (!p || !t->failed || page_document_id(p) != g_check.doc) {
        check_end();
        return INFINITY;
    }
    Net* net = browser_net(tab_browser(t));
    if (!step(net))
        return MIN(now + 4 * LOOK_MS, g_check.stage == AT_NAME ? INFINITY : g_check.until);
    g_check.f.now = wall_ms();
    PG(show(t));
    win_dirty(t->win, DIRTY(win_layer(t)));
    return now + LOOK_MS;
}

/**
 * Begin with the checks for the page that a tab failed to load.
 * @param t (Tab*)
 * @return (void)
 */
static void check_begin(Tab* t) {
    Page* p  = tab_web_page(t);
    Net* net = browser_net(tab_browser(t));
    Url u;
    check_end();
    if (!net || !url_parse(t->hop ? str_c(t->hop) : tab_url(t), NULL, &u))
        return;
    g_check.of       = app_now;
    g_check.tab      = t->id;
    g_check.doc      = page_document_id(p);
    g_check.url      = u;
    g_check.f.secure = str_eq(u.scheme, S("https"));
    g_check.f.inside = host_is_inside(u.host);
    g_check.f.up     = os_net_up();
    g_check.f.now    = wall_ms();
    g_check.f.built  = built_at();
    lookup_begin(net);
    show(t);
    plat_wake();
}

/**
 * End the checks that are for a tab, which is about to go.
 * @param t (Tab*)
 * @return (void)
 */
void trouble_drop(Tab* t) {
    if (g_check.of == app_now && g_check.tab == t->id)
        check_end();
    free(t->hop);
    t->hop = NULL;
}

/**
 * Give an error page the look of what is found.
 * @param o (Doc*) before page_head
 * @return (void)
 */
void trouble_style(Doc* o) {
    o->more  = looks;
    o->nmore = ARRAY_LEN(looks);
}

/**
 * Tell whether something can be found out about an error: not when the site answered.
 * @param err (Str)
 * @return (bool)
 */
static bool can_check(Str err) {
    static const Str kinds[] = {S("dns: "), S("connect: "), S("tls: "), S("timeout: "),
                                S("http: ")};
    if (str_find(err, S("redirect")) >= 0)
        return false;
    for (size_t i = 0; i < ARRAY_LEN(kinds); i++)
        if (str_starts(err, kinds[i]))
            return true;
    return false;
}

/**
 * Append the address that is behind the one of an ad.
 * @param main (Element*)
 * @param buttons (Element*)
 * @param url (Str)
 * @return (void)
 */
static void put_beyond(Element* main, Element* buttons, Str url) {
    Buf to = {0}, label = {0};
    if (trouble_beyond(url, false, &to)) {
        Buf host = {0};
        idna_to_unicode(short_host(buf_str(&to)), &host);
        buf_printf(&label, tr("Go to " STR_FMT), STR_ARG(buf_str(&host)));
        Element* a = link_to(buttons, "btn", buf_str(&to), buf_str(&label));
        node_remove(&a->n);
        node_insert(&buttons->n, &a->n, buttons->n.first);
        if (a->n.next)
            el_set(as_el(a->n.next), A_class, S("btn alt"));
        say(main, T_p, NULL,
            S("This is the address of an ad or a counter, which only sends you on. The page behind "
              "it is this one, and can be opened without it:"));
        node_append(&add(main, T_p, "goal")->n, text_new(main->n.doc, buf_str(&to)));
        buf_free(&host);
    }
    buf_free(&to);
    buf_free(&label);
}

/**
 * Offer what lets the sign-in page of a network load, when the chosen name server is out of reach.
 * @param main (Element*)
 * @param buttons (Element*) in it
 * @return (void)
 */
static void offer_sign_in(Element* main, Element* buttons) {
    if (app.prof.incognito || !app.prof.set.dns[0])
        return;
    say(main, T_p, NULL,
        S("A hotel or caf\xC3\xA9 network may want you to sign in first, and until then your name "
          "server cannot be reached. You can have your system look up names for 10 minutes; the "
          "network can then read which sites you open."));
    link_to(buttons, "btn alt", S(SIGN_IN_LINK), S("Sign In to This Network"));
}

/**
 * Append to an error page what can be done about it besides trying again.
 * @param t (Tab*) or NULL
 * @param main (Element*)
 * @param buttons (Element*) in it
 * @param url (Str) that was asked for
 * @param err (Str)
 * @return (void)
 */
void trouble_offers(Tab* t, Element* main, Element* buttons, Str url, Str err) {
    if (!t)
        return;
    const Str hop = t->hop ? str_c(t->hop) : url;
    put_beyond(main, buttons, hop);
    if (str_eq(err, S(NET_PROXY_UNKNOWN))) {
        if (!app.prof.incognito)
            link_to(buttons, "btn alt", S(PROXY_LINK), S("Proxy Settings"));
        link_to(buttons, "btn alt", S(DIRECT_LINK), S("Connect Without a Proxy"));
    }
    if (str_eq(err, S(NAME_SILENT_ERR)))
        offer_sign_in(main, buttons);
    if (!can_check(err))
        return;
    Url a, b;
    if (url_parse(url, NULL, &a)) {
        if (url_parse(hop, NULL, &b)) {
            Buf text = {0};
            if (!url_near(&a, &b)) {
                buf_printf(&text,
                           tr("The address you opened leads on to " STR_FMT ", and that failed."),
                           STR_ARG(b.host));
                say(main, T_p, NULL, buf_str(&text));
            }
            buf_free(&text);
            url_free(&b);
        }
        url_free(&a);
    }
    link_to(buttons, "btn alt check", S(CHECK_LINK), S("Find the Cause"));
    Element* box = add(main, T_div, "found");
    el_set(box, A_role, S("status"));
}

/**
 * Do what a link of an error page says.
 * @param t (Tab*)
 * @param url (Str)
 * @return (bool) false when it is an ordinary link
 */
bool trouble_follow(Tab* t, Str url) {
    Page* p = tab_web_page(t);
    if (!t->failed || !p)
        return false;
    if (str_eq(url, S(DIRECT_LINK))) {
        proxy_go_without();
        tab_reload(t);
        return true;
    }
    if (str_eq(url, S(SIGN_IN_LINK))) {
        dns_sign_in();
        tab_reload(t);
        return true;
    }
    if (str_eq(url, S(PROXY_LINK)) || str_eq(url, S(DNS_LINK))) {
        page_navigate(p, url);
        return true;
    }
    if (!str_eq(url, S(CHECK_LINK)))
        return false;
    Element* m      = page_main(p);
    Element* button = m ? part_of(m, "check") : NULL;
    if (button)
        node_remove(&button->n);
    check_begin(t);
    return true;
}

/**
 * Note where the document of a tab is asked for, which redirects change.
 * @param t (Tab*) or NULL
 * @param url (Str)
 * @return (void)
 */
void trouble_hop(Tab* t, Str url) {
    if (t)
        set_z(&t->hop, url);
}

/**
 * Open the address behind the ad that the last message was about.
 * @param w (Win*)
 * @return (void)
 */
static void open_beyond(Win* w) {
    if (g_beyond)
        win_open(w, str_c(g_beyond), true, -1);
    set_z(&g_beyond, S(""));
}

/**
 * Offer the page behind the address of an ad that was refused a window.
 * @param t (Tab*) from which it was to open
 * @param url (Str)
 * @return (void)
 */
void trouble_blocked(Tab* t, Str url) {
    Buf to = {0}, text = {0};
    if (t->win && win_tab(t->win) == t && trouble_beyond(url, true, &to)) {
        set_z(&g_beyond, buf_str(&to));
        buf_printf(&text, tr("An ad address was blocked. It leads to " STR_FMT),
                   STR_ARG(short_host(buf_str(&to))));
        buf_putc(&text, 0);
        win_toast_call(t->win, text.p, "Open Page", open_beyond);
    }
    buf_free(&to);
    buf_free(&text);
}
