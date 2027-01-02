#include "vault.h"
#include "window_priv.h"
#include <openssl/crypto.h>

struct DlLogin {
    u32 number;
    char *url, *origin, *realm;
    Headers offer;
    Buf who;
    u32 nc;
    int tries;
    bool waits, renew;
};

enum { TRIES = 5 };

/**
 * Forget what was sent, and that a server asked.
 * @param d (Download*)
 * @return (void)
 */
void dl_login_free(Download* d) {
    DlLogin* g = d->login;
    if (!g)
        return;
    secret_free(&g->who);
    headers_free(&g->offer);
    free(g->url);
    free(g->origin);
    free(g->realm);
    free(g);
    d->login = NULL;
}

/**
 * Keep what a server says about how it wants to be told.
 * @param g (DlLogin*)
 * @param h (const Headers*) of its answer
 * @return (void)
 */
static void keep_offer(DlLogin* g, const Headers* h) {
    const Str name = S("WWW-Authenticate");
    headers_free(&g->offer);
    for (size_t i = 0; i < h->n; i++)
        if (str_ieq(h->p[i].name, name))
            headers_add(&g->offer, name, h->p[i].value);
    g->nc = 0;
}

/**
 * Take an answer that asks for a name and a password: the download waits for the user.
 * @param d (Download*) active
 * @param r (const NetResponse*) in d->req, which is ended
 * @return (bool) false: it is no such answer, or there is nobody to ask
 */
bool dl_login_wants(Download* d, const NetResponse* r) {
    static u32 numbers;
    Buf said = {0}, realm = {0}, origin = {0};
    bool stale = false;
    if (d->login && r->status < 400)
        d->login->tries = 0;
    if (r->status != 401 || !str_starts(r->raw_url.href, S("http")) || !app_front() ||
        (d->login && d->login->tries >= TRIES) || !net_login_offered(&r->headers, &said, &stale)) {
        buf_free(&said);
        return false;
    }
    url_origin(&r->raw_url, &origin);
    if (d->login && !str_eq(str_c(d->login->origin), buf_str(&origin)))
        dl_login_free(d);
    if (!d->login)
        d->login = xcalloc(1, sizeof *d->login);
    DlLogin* g = d->login;
    g->number  = ++numbers;
    g->waits   = true;
    g->renew   = stale && g->who.n;
    keep_offer(g, &r->headers);
    latin1_to_utf8((const u8*)said.p, said.n, &realm);
    buf_free(&said);
    set_z(&g->url, r->raw_url.href);
    set_z(&g->origin, buf_str(&origin));
    set_z(&g->realm, str_cut(buf_str(&realm), 200));
    buf_free(&realm);
    buf_free(&origin);
    net_cancel(d->req);
    d->req = NULL;
    plat_wake();
    return true;
}

/**
 * Tell whether a download waits for a name and a password.
 * @param d (const Download*)
 * @return (bool)
 */
bool dl_login_waits(const Download* d) { return d->login && d->login->waits; }

/**
 * Return the address to ask for: that of the server which has asked for the password, as a redirect
 * to it would not take the password along.
 * @param d (const Download*)
 * @return (Str)
 */
Str dl_login_url(const Download* d) {
    return str_c(d->login && d->login->who.n ? d->login->url : d->url);
}

/**
 * Append what an address has behind its host, as a request asks for it.
 * @param u (const Url*)
 * @param out (Buf*)
 * @return (void)
 */
static void target_of(const Url* u, Buf* out) {
    const ptrdiff_t at   = str_find(u->href, S("://"));
    const Str rest       = at < 0 ? S("") : str_sub(u->href, (size_t)at + 3, u->href.n);
    const ptrdiff_t path = str_find_ch(rest, '/'), hash = str_find_ch(rest, '#');
    if (path >= 0)
        buf_puts(out, str_sub(rest, (size_t)path, hash < 0 ? rest.n : (size_t)hash));
}

/**
 * Add the name and the password to a request, if it goes to the origin that they are for.
 * @param d (const Download*)
 * @param url (Str)
 * @param h (Headers*)
 * @return (void)
 */
void dl_login_add(const Download* d, Str url, Headers* h) {
    DlLogin* g = d->login;
    Url u;
    Buf origin = {0}, target = {0}, value = {0};
    if (!g || !g->who.n || !url_parse(url, NULL, &u))
        return;
    url_origin(&u, &origin);
    if (str_eq(buf_str(&origin), str_c(g->origin))) {
        const Str who      = buf_str(&g->who);
        const ptrdiff_t at = str_find_ch(who, '\n');
        target_of(&u, &target);
        buf_reserve(&value, 4096);
        if (net_login_value(&g->offer,
                            &(NetLoginUse){d->repost ? S("POST") : S("GET"), buf_str(&target),
                                           str_sub(who, 0, at < 0 ? who.n : (size_t)at),
                                           at < 0 ? S("") : str_sub(who, (size_t)at + 1, who.n),
                                           ++g->nc},
                            &value))
            headers_set(h, S("Authorization"), buf_str(&value));
    }
    secret_free(&value);
    buf_free(&target);
    buf_free(&origin);
    url_free(&u);
}

/**
 * Return the download that a question was about, if it still waits for the answer.
 * @param number (u32)
 * @return (Download*) or NULL
 */
static Download* still(u32 number) {
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        if (d->state == DL_ACTIVE && dl_login_waits(d) && d->login->number == number)
            return d;
    }
    return NULL;
}

/**
 * Get a name and a password for a download.
 * @param w (Win*)
 * @param g (const DlLogin*) copied before anything is asked
 * @param both (Buf*)
 * @return (bool)
 */
static bool get_login(Win* w, const DlLogin* g, Buf* both) {
    Buf head = {0}, more = {0};
    char *origin = str_dupz(str_c(g->origin)), *url = str_dupz(str_c(g->url));
    const bool bare =
        !str_starts(str_c(origin), S("https:")) && !host_is_local(url_host_of(str_c(origin)));
    const bool again = g->tries > 0;
    buf_printf(&head, tr("Log in to " STR_FMT), STR_ARG(url_host_of(str_c(url))));
    buf_putc(&head, 0);
    buf_puts(&more, tr_text(S("The server of a download asks for a name and a password.")));
    buf_putc(&more, '\n');
    if (again)
        buf_puts(&more, tr_text(S("It did not take the last ones.\n")));
    if (*g->realm)
        buf_printf(&more, tr("The site says: " STR_FMT "\n"), STR_ARG(str_c(g->realm)));
    if (bare)
        buf_puts(&more, tr_text(S("The password will be sent without encryption.")));
    bool ok = !bare && !again && login_saved(w, str_c(origin), both);
    if (!ok && !w->closing)
        ok = login_dialog(w, head.p, str_trim(buf_str(&more)), str_c(url), both) == 1;
    buf_free(&head);
    buf_free(&more);
    free(origin);
    free(url);
    return ok;
}

/**
 * Ask the user for the downloads that wait for a name and a password, one after the other.
 * @return (void)
 */
void dl_login_pump(void) {
    static bool busy;
    if (busy)
        return;
    busy = true;
    for (size_t i = 0; i < app.prof.dls.n; i++) {
        Download* d = app.prof.dls.p[i];
        Win* w      = app_front();
        Buf both    = {0};
        if (d->state != DL_ACTIVE || !dl_login_waits(d) || !w || app.in_page)
            continue;
        const u32 number = d->login->number;
        const bool renew = d->login->renew;
        const bool ok    = renew || get_login(w, d->login, &both);
        d                = still(number);
        if (d) {
            d->login->waits = false;
            d->login->tries++;
            if (ok && !renew) {
                secret_free(&d->login->who);
                buf_reserve(&d->login->who, both.n);
                buf_puts(&d->login->who, buf_str(&both));
            }
            download_login(d, ok);
        }
        secret_free(&both);
        break;
    }
    busy = false;
}
