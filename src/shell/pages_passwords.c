#include "os.h"
#include "otp.h"
#include "pages_priv.h"
#include "vault.h"
#include <openssl/crypto.h>
#include <stdio.h>
#include <time.h>
#define ROWS 200

static size_t gone;

/**
 * Return the login that a row is about, or NULL.
 * @param row (Element*)
 * @return (const Login*)
 */
static const Login* login_of(Element* row) {
    return vault_find(
        strtoull(get_data(row, "data-id").n ? get_data(row, "data-id").p : "0", NULL, 16));
}

/**
 * Append what is wrong with the password of a login.
 * @param parent (Element*)
 * @param g (const Login*)
 * @return (void)
 */
static void put_faults(Element* parent, const Login* g) {
    Buf b = {0};
    if (g->weak)
        buf_puts(&b, tr_text(S("Easy to guess")));
    if (g->reused)
        buf_printf(&b,
                   g->weak ? trn((u64)g->reused, ", and used on %d other site",
                                 ", and used on %d other sites")
                           : trn((u64)g->reused, "Used on %d other site", "Used on %d other sites"),
                   g->reused);
    if (b.n)
        say(parent, T_span, "where fault", buf_str(&b));
    buf_free(&b);
}

/**
 * Append the row of a login.
 * @param l (Library*)
 * @param g (const Login*)
 * @param icons (IconCache*)
 * @return (void)
 */
static void put_login(Library* l, const Login* g, IconCache* icons) {
    Element* r = listed_row(l->list, "row");
    Buf site   = {0};
    vault_origin_shown(str_c(g->origin), &site);
    set_data(r, "data-id", "%llx", (unsigned long long)g->id);
    put_icon(&app.prof, r, str_c(g->origin), icons);
    Element* t = add(r, T_div, "t");
    say_marked(link_to(t, "name", str_c(g->origin), S("")), &l->words, buf_str(&site));
    if (*g->user) {
        Element* user = put_button(t, "u", "user", "");
        el_set(user, A_title, tr_text(S("Copy name")));
        say_marked(user, &l->words, str_c(g->user));
    } else
        say(t, T_span, "u", S("No name"));
    put_faults(t, g);
    Element* does = add(r, T_div, "does");
    if (g->code)
        put_button(does, "flat quiet", "now", "Copy Code");
    put_button(does, "flat quiet", "copy", "Copy Password");
    put_button(does, "flat quiet", "edit", "Edit");
    put_cross(does, "del", "Remove password");
    buf_free(&site);
}

/**
 * Tell whether a login is among those that are wanted.
 * @param l (Library*)
 * @param g (const Login*)
 * @return (bool)
 */
static bool wanted(Library* l, const Login* g) {
    const Str only = get_data(l->list, "data-only");
    if ((str_eq(only, S("weak")) && !g->weak) || (str_eq(only, S("reused")) && !g->reused))
        return false;
    return words_score(&l->words, str_c(g->user), str_c(g->origin)) > 0;
}

/**
 * Say what there is when there are no rows.
 * @param l (Library*)
 * @return (void)
 */
static void put_nothing(Library* l) {
    if (vault_state() == SECRET_NO_STORE)
        say(l->list, T_p, "dim after", S(APP_NAME " cannot keep passwords on this system yet."));
    else if (vault_state() != SECRET_OK) {
        say(l->list, T_p, "dim after",
            vault_state() == SECRET_DENIED
                ? S("The system did not let this browser read its saved passwords.")
                : S("The saved passwords could not be read. Nothing was changed."));
        put_button(l->list, "btn alt", "again", "Try Again");
    } else if (!vault_count()) {
        Buf b = {0};
        buf_printf(&b,
                   tr("When you sign in to a site, " APP_NAME " offers to save the password. "
                      "It is kept %s."),
                   tr(os_brand.vault));
        say(l->list, T_p, "dim after", buf_str(&b));
        buf_free(&b);
    } else
        say(l->list, T_p, "dim after", S("No password matches."));
}

/**
 * List the sites that are not asked about, below all logins.
 * @param l (Library*)
 * @return (void)
 */
static void put_nevers(Library* l) {
    const char* const* sites;
    const size_t n = vault_nevers(&sites);
    if (!n || library_searching(l) || get_data(l->list, "data-only").n)
        return;
    say(l->list, T_h2, NULL, S("Never saved for"));
    for (size_t i = 0; i < n; i++) {
        Element* r = listed_row(l->list, "row");
        Buf site   = {0};
        vault_origin_shown(str_c(sites[i]), &site);
        link_to(add(r, T_div, "t"), "name", str_c(sites[i]), buf_str(&site));
        put_button(add(r, T_div, "does"), "flat quiet", "ask", "Ask Again");
        buf_free(&site);
    }
}

/**
 * Append the next rows, up to a number of them.
 * @param l (Library*)
 * @param rows (int)
 * @return (void)
 */
static void put_rows(Library* l, int rows) {
    IconCache icons = {0};
    size_t i        = (size_t)num_data(l->list, "data-next");
    for (; i < vault_count() && rows > 0; i++)
        if (wanted(l, vault_at(i))) {
            put_login(l, vault_at(i), &icons);
            rows--;
        }
    icon_cache_free(&icons);
    set_data(l->list, "data-next", "%zu", i);
    if (!l->list->n.first)
        put_nothing(l);
    if (i >= vault_count())
        put_nevers(l);
}

/**
 * Say above the list how many passwords ought to be changed, with buttons that show only those.
 * @param l (Library*)
 * @return (void)
 */
static void put_findings(Library* l) {
    static u32 checked;
    size_t weak = 0, reused = 0;
    if (checked != vault_gen()) {
        vault_check();
        checked = vault_gen();
    }
    for (size_t i = 0; i < vault_count(); i++) {
        weak += vault_at(i)->weak;
        reused += vault_at(i)->reused > 0;
    }
    const Str only = get_data(l->list, "data-only");

    const struct {
        const char *act, *one, *more;
        size_t n;
    } all[] = {{"weak", "1 is easy to guess", "%zu are easy to guess", weak},
               {"reused", "1 is used on several sites", "%zu are used on several sites", reused}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        char label[60];
        snprintf(label, sizeof label, tr(all[i].n == 1 ? all[i].one : all[i].more), all[i].n);
        const bool on = str_eq(only, str_c(all[i].act));
        if (all[i].n || on) {
            Element* b = put_button(l->found, on ? "flat chosen" : "flat", all[i].act, label);
            el_set(b, ATOM("aria-pressed"), on ? S("true") : S("false"));
        }
    }
    if (only.n)
        put_button(l->found, "flat", "all", "Show All");
}

/**
 * Make all rows anew.
 * @param l (Library*)
 * @param rows (int)
 * @return (void)
 */
static void fill(Library* l, int rows) {
    library_empty(l);
    set_data(l->list, "data-next", "%d", 0);
    if (vault_state() == SECRET_OK)
        put_findings(l);
    set_data(l->list, "data-gen", "%u", vault_gen());
    put_rows(l, rows);
}

/**
 * Make as many rows anew as there are.
 * @param l (Library*)
 * @return (void)
 */
static void refill(Library* l) { fill(l, MAX(ROWS, library_rows(l))); }

/**
 * Build about:passwords.
 * @param query (Str)
 * @param o (Doc*)
 * @return (void)
 */
void page_passwords(Str query, Doc* o) {
    Library l;
    library_build(o, S("Passwords"), "Search passwords", query, &l);
    put_button(l.tools, "flat", "add", "Add");
    link_to(l.tools, "flat", S("about:import#passwords"), S("Import\xE2\x80\xA6"));
    Element* b = put_button(l.tools, "flat opens", "menu", "More");
    el_set(b, ATOM("aria-expanded"), S("false"));
    Element* menu = add(l.tools, T_div, "menu");
    put_button(menu, NULL, "export", "Export\xE2\x80\xA6");
    put_button(menu, NULL, "lock", "Lock Now");
    put_button(menu, NULL, "passkeys", "Passkeys");
    put_button(menu, NULL, "settings", "Settings");
    fill(&l, ROWS);
    library_free(&l);
    library_listen(o->page, LIB_PASSWORDS);
}

/**
 * Return the row of a login, or NULL.
 * @param l (Library*)
 * @param id (u64)
 * @return (Element*)
 */
static Element* row_at(Library* l, u64 id) {
    char key[24];
    snprintf(key, sizeof key, "%llx", (unsigned long long)id);
    for (Element* r = el_first_child(&l->list->n); r; r = el_next_sibling(r))
        if (row_of(r) == r && str_eq(get_data(r, "data-id"), str_c(key)))
            return r;
    return NULL;
}

/**
 * Append a field for editing below its label.
 * @param form (Element*)
 * @param tag (Atom)
 * @param cls (const char*)
 * @param label (const char*)
 * @param value (Str)
 * @return (Element*)
 */
Element* library_field(Element* form, Atom tag, const char* cls, const char* label, Str value) {
    Element* box = add(form, T_label, "line");
    say(box, T_span, "k", str_c(label));
    Element* in = add(box, tag, cls);
    el_set(in, A_autocomplete, S("off"));
    el_set(in, ATOM("spellcheck"), S("false"));
    el_set(in, ATOM("autocapitalize"), S("off"));
    if (tag == T_input) {
        el_set(in, A_type, S("text"));
        el_set(in, A_value, value);
    } else {
        el_set(in, A_rows, S("2"));
        control_set_value(in, value);
    }
    return in;
}

/**
 * Append since when a login is here and has its password.
 * @param form (Element*)
 * @param g (const Login*)
 * @return (void)
 */
static void put_dates(Element* form, const Login* g) {
    const struct {
        const char* what;
        f64 when;
    } all[] = {{"Saved", g->made}, {"password from", g->changed}, {"last used", g->used}};

    Buf b = {0};
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        const time_t t = (time_t)(all[i].when / 1000);
        struct tm tm;
        char day[40];
        if (!t || !os_local_time(t, &tm) || !words_time(day, sizeof day, "%e %B %Y", &tm))
            continue;
        buf_printf(&b, "%s%s %s", b.n ? ", " : "", all[i].what, day + (*day == ' '));
    }
    if (b.n)
        say(form, T_span, "sub", buf_str(&b));
    buf_free(&b);
}

/**
 * Put fields in the place of a row's contents.
 * @param l (Library*)
 * @param row (Element*)
 * @param g (const Login*) or NULL for a new one
 * @param s (const LoginSecret*)
 * @return (void)
 */
static void put_form(Library* l, Element* row, const Login* g, const LoginSecret* s) {
    while (row->n.first)
        node_remove(row->n.first);
    Element* f    = add(row, T_form, "edit");
    Element* site = library_field(f, T_input, "site", "Site", str_c(g ? g->origin : ""));
    library_field(f, T_input, "user", "Name", str_c(g ? g->user : ""));
    Element* pass = library_field(f, T_input, "pass", "Password", s->pass);
    el_set(pass, A_type, S("password"));
    Element* tools = add(pass->n.parent ? as_el(pass->n.parent) : f, T_span, "beside");
    put_button(tools, "flat", "show", "Show");
    put_button(tools, "flat", "make", "Make New");
    Element* code = library_field(f, T_input, "code", "One-time code", s->code);
    el_set(code, A_type, S("password"));
    el_set(code, A_placeholder, tr_text(S("The key or otpauth:// link that the site gives you")));
    say(f, T_span, "sub", S(OTP_WARNING));
    library_field(f, T_textarea, "about", "Note", s->note);
    Element* bar = add(f, T_div, "bar");
    el_set(put_button(bar, "btn", "save", "Save"), A_type, S("submit"));
    put_button(bar, "btn alt", "cancel", "Cancel");
    if (s->old.n)
        put_button(bar, "btn alt", "older", "Copy Previous Password");
    el_set(add(bar, T_span, "bad"), A_role, S("alert"));
    if (g)
        put_dates(f, g);
    page_set_focus(l->page, g ? pass : site, false);
}

/**
 * Ask the owner for a login, and read its secrets.
 * @param g (const Login*)
 * @param what (const char*) such as "copy"
 * @param out (LoginSecret*) free it with login_secret_free
 * @return (bool)
 */
static bool open_login(const Login* g, const char* what, LoginSecret* out) {
    const u64 id = g->id;
    Buf why      = {0};
    buf_puts(&why, tr_text(str_c(what)));
    vault_origin_shown(str_c(g->origin), &why);
    buf_putc(&why, 0);
    const bool open = vault_unlock(why.p);
    buf_free(&why);
    return open && vault_secret(id, out);
}

/**
 * Open the fields for a login.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void edit_login(Library* l, Element* row) {
    const Login* g = login_of(row);
    LoginSecret s;
    if (!g)
        return;
    const u64 id = g->id;
    if (!open_login(g, "show the password for ", &s)) {
        library_say(l, false, "The password stays locked", S(""), "");
        return;
    }
    refill(l);
    if ((row = row_at(l, id)))
        put_form(l, row, vault_find(id), &s);
    login_secret_free(&s);
}

/**
 * Open empty fields for another login, above the others.
 * @param l (Library*)
 * @return (void)
 */
static void add_login(Library* l) {
    refill(l);
    Element* row = el_new(l->list->n.doc, NS_HTML, T_div);
    el_set(row, A_class, S("row"));
    set_data(row, "data-id", "%d", 0);
    node_insert(&l->list->n, &row->n, l->list->n.first);
    put_form(l, row, NULL, &(LoginSecret){.pass = S(""), .note = S(""), .code = S("")});
    page_scroll_to(l->page, 0, 0, false);
}

/**
 * End editing a row; focus its link.
 * @param l (Library*)
 * @param id (u64)
 * @return (void)
 */
static void end_edit(Library* l, u64 id) {
    Element* form = part_of(l->list, "edit");
    if (form) {
        control_set_value(part_of(form, "pass"), S(""));
        control_set_value(part_of(form, "code"), S(""));
    }
    refill(l);
    Element* row = row_at(l, id);
    page_set_focus(l->page, row ? part_of(row, "name") : l->search, false);
}

/**
 * Say what is wrong with a field.
 * @param l (Library*)
 * @param row (Element*)
 * @param cls (const char*) of the field
 * @param why (const char*)
 * @return (void)
 */
static void complain(Library* l, Element* row, const char* cls, const char* why) {
    node_set_text_content(&part_of(row, "bad")->n, str_c(why));
    page_set_focus(l->page, part_of(row, cls), false);
}

/**
 * Read the origin of a site that was entered.
 * @param s (Str)
 * @param out (Buf*)
 * @return (bool) false when it is no address of the web
 */
static bool origin_entered(Str s, Buf* out) {
    Buf full = {0};
    Url u    = {0};
    s        = str_trim(s);
    if (str_find(s, S("://")) < 0)
        buf_puts(&full, S("https://"));
    buf_puts(&full, s);
    const bool ok =
        s.n && url_parse(buf_str(&full), NULL, &u) && str_starts(u.href, S("http")) && u.host.n;
    if (ok)
        url_origin(&u, out);
    url_free(&u);
    buf_free(&full);
    return ok;
}

/**
 * Take over what was entered in a row, or say what is wrong.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void save_edit(Library* l, Element* row) {
    const Login* g = login_of(row);
    const u64 id   = g ? g->id : 0;
    const Str user = str_trim(control_value(part_of(row, "user")));
    const Str pass = control_value(part_of(row, "pass"));
    const Str note = control_value(part_of(row, "about"));
    const Str code = str_trim(control_value(part_of(row, "code")));
    Buf origin     = {0};
    u64 now        = 0;
    if (!origin_entered(control_value(part_of(row, "site")), &origin))
        complain(l, row, "site", "This is not the address of a site.");
    else if (!pass.n)
        complain(l, row, "pass", "The password is missing.");
    else if (code.n && !otp_known(code))
        complain(l, row, "code", "This is not a key for one-time codes.");
    else if (!vault_unlock("change a password"))
        complain(l, row, "pass", "Not saved: the passwords are locked.");
    else {
        bool taken = false;
        for (size_t i = 0; i < vault_count(); i++) {
            const Login* o = vault_at(i);
            taken |= o->id != id && str_eq(str_c(o->origin), buf_str(&origin)) &&
                     str_eq(str_c(o->user), user);
        }
        if (taken)
            complain(l, row, "user", "There is a password for this name already.");
        else if (!vault_edit(id, buf_str(&origin), user, pass, note, &now) ||
                 !vault_code(now, code))
            complain(l, row, "pass", "This could not be saved: it is too long or was refused.");
        else {
            pages_touch(LIB_PASSWORDS);
            end_edit(l, now);
        }
    }
    buf_free(&origin);
}

/**
 * Show what is entered as a password, or hide it.
 * @param row (Element*)
 * @param on (bool)
 * @return (void)
 */
static void show_pass(Element* row, bool on) {
    Element* b = part_of(row, "beside");
    el_set(part_of(row, "pass"), A_type, on ? S("text") : S("password"));
    el_set(part_of(row, "code"), A_type, on ? S("text") : S("password"));
    if (b)
        node_set_text_content(b->n.first, on ? S("Hide") : S("Show"));
}

/**
 * Put a new password into the field of a row, and show it.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void make_pass(Library* l, Element* row) {
    const Settings* set = &app.prof.set;
    Buf b               = {0};
    Element* in         = part_of(row, "pass");
    pass_generate(&(GenPrefs){set->gen_length, set->gen_kinds, !set->gen_plain}, S(""), 0, 0, &b);
    control_set_value(in, buf_str(&b));
    page_control_text_changed(l->page, in);
    secret_free(&b);
    show_pass(row, true);
}

/**
 * Copy a password for a while.
 * @param l (Library*)
 * @param row (Element*)
 * @param old (bool) the one before the last change
 * @return (void)
 */
static void copy_pass(Library* l, Element* row, bool old) {
    const Login* g = login_of(row);
    LoginSecret s;
    if (!g)
        return;
    if (!open_login(g, "copy the password for ", &s)) {
        library_say(l, false, "The password stays locked", S(""), "");
        return;
    }
    const bool ok = secret_copy(old ? s.old : s.pass);
    login_secret_free(&s);
    if (!ok) {
        library_say(l, false, "This could not be copied", S(""), "");
        return;
    }
    char after[160];
    snprintf(after, sizeof after, tr(". The clipboard is cleared in %d seconds"), SECRET_COPY_S);
    library_say(l, false, old ? "Previous password copied" : "Password copied", S(""), after);
}

/**
 * Copy the one-time code of now for a while.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void copy_code(Library* l, Element* row) {
    const Login* g = login_of(row);
    LoginSecret s;
    Otp o;
    char code[12];
    if (!g)
        return;
    if (!open_login(g, "copy the one-time code for ", &s)) {
        library_say(l, false, "The password stays locked", S(""), "");
        return;
    }
    const f64 now = wall_ms();
    const bool ok = otp_parse(s.code, &o) && otp_code(&o, now, code) && secret_copy(str_c(code));
    if (ok)
        vault_code_used(g->id, s.code);
    login_secret_free(&s);
    char after[80] = "";
    const int left = ok ? otp_left(&o, now) : 0;
    if (left)
        snprintf(
            after, sizeof after,
            trn((u64)left, ". It is good for %d more second", ". It is good for %d more seconds"),
            left);
    library_say(l, false, ok ? "One-time code copied" : "This could not be copied", S(""),
                ok ? after : "");
    OPENSSL_cleanse(&o, sizeof o);
    OPENSSL_cleanse(code, sizeof code);
}

/**
 * Tell whether the user is in a field of a login that is a secret, so that what is copied there
 * must not stay on the clipboard.
 * @param p (Page*)
 * @return (bool)
 */
bool passwords_reveals(Page* p) {
    const Element* e = str_starts(page_url(p)->href, S("about:passwords")) ? page_focused(p) : NULL;
    const Str cls    = e ? el_get(e, A_class) : S("");
    return str_eq(cls, S("pass")) || str_eq(cls, S("about")) || str_eq(cls, S("code"));
}

/**
 * Remove a login, which Undo can bring back.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void remove_login(Library* l, Element* row) {
    const Login* g = login_of(row);
    if (!g)
        return;
    Buf name = {0};
    vault_origin_shown(str_c(g->origin), &name);
    if (!library_undo(l->page)) {
        vault_forget_undo();
        gone = 0;
    }
    const int focused = library_focused_row(l);
    if (!vault_remove(g->id))
        library_say(l, false, "This could not be removed: the password store refused it", S(""),
                    "");
    else {
        gone++;
        pages_touch(LIB_PASSWORDS);
        refill(l);
        char many[80];
        snprintf(many, sizeof many, tr("%zu passwords"), gone);
        library_say(l, true, gone == 1 ? "Removed the password for " : "Removed ",
                    gone == 1 ? buf_str(&name) : S(""), gone == 1 ? "" : many);
        library_focus_row(l, focused);
    }
    buf_free(&name);
}

/**
 * Bring back the logins that were removed last.
 * @param l (Library*)
 * @return (void)
 */
static void undo(Library* l) {
    const bool any = gone > 0;
    while (gone && vault_undo())
        gone--;
    pages_touch(LIB_PASSWORDS);
    refill(l);
    if (gone)
        library_say(l, true, "The password store refused to bring this back", S(""), "");
    else if (!any)
        library_say(l, false, "This was undone already, or is too long ago", S(""), "");
    else
        library_quiet(l);
}

/**
 * Do what a button of the page says that is not about one row.
 * @param l (Library*)
 * @param act (Str)
 * @return (void)
 */
static void act_on_all(Library* l, Str act) {
    if (str_eq(act, S("undo")))
        undo(l);
    else if (str_eq(act, S("add")))
        add_login(l);
    else if (str_eq(act, S("again"))) {
        vault_retry();
        refill(l);
    } else if (str_eq(act, S("weak")) || str_eq(act, S("reused")) || str_eq(act, S("all"))) {
        const bool off = str_eq(act, S("all")) || str_eq(act, get_data(l->list, "data-only"));
        el_set(l->list, ATOM("data-only"), off ? S("") : act);
        fill(l, ROWS);
    } else if (str_eq(act, S("lock"))) {
        vault_lock();
        pages_touch(LIB_PASSWORDS);
        library_say(l, false, "Passwords are locked", S(""), "");
    } else if (str_eq(act, S("export")))
        passwords_export(l);
    else if (str_eq(act, S("settings")))
        page_navigate(l->page, S("about:settings#passwords"));
    else if (str_eq(act, S("passkeys")))
        page_navigate(l->page, S("about:passkeys"));
}

/**
 * Do what a button of a row says.
 * @param l (Library*)
 * @param act (Str)
 * @param row (Element*)
 * @return (void)
 */
static void act_on(Library* l, Str act, Element* row) {
    Element* pass  = part_of(row, "pass");
    const Login* g = login_of(row);
    if (str_eq(act, S("ask"))) {
        if (!vault_never(el_get(part_of(row, "name"), A_href), false))
            library_say(l, false, "This could not be changed: the password store refused it", S(""),
                        "");
        pages_touch(LIB_PASSWORDS);
        refill(l);
    } else if (str_eq(act, S("del")))
        remove_login(l, row);
    else if (str_eq(act, S("edit")))
        edit_login(l, row);
    else if (str_eq(act, S("copy")) || str_eq(act, S("older")))
        copy_pass(l, row, str_eq(act, S("older")));
    else if (str_eq(act, S("now")))
        copy_code(l, row);
    else if (str_eq(act, S("user")) && g) {
        const bool ok = secret_copy(str_c(g->user));
        library_say(l, false, ok ? "Name copied" : "This could not be copied", S(""), "");
    } else if (str_eq(act, S("save")))
        save_edit(l, row);
    else if (str_eq(act, S("cancel")))
        end_edit(l, g ? g->id : 0);
    else if (str_eq(act, S("make")) && pass)
        make_pass(l, row);
    else if (str_eq(act, S("show")) && pass) {
        const bool hidden = str_eq(el_get(pass, A_type), S("password"));
        if (!hidden || !g || vault_unlock("show a password"))
            show_pass(row, hidden);
    }
}

/**
 * Handle a key in a row or in its fields.
 * @param ev (const LiveEvent*)
 * @param l (Library*)
 * @param row (Element*)
 * @return (bool)
 */
static bool key(const LiveEvent* ev, Library* l, Element* row) {
    if (part_of(row, "edit")) {
        if (!str_eq(ev->key, S("Escape")))
            return false;
        const Login* g = login_of(row);
        end_edit(l, g ? g->id : 0);
        return true;
    }
    if (!str_eq(ev->key, S("Backspace")) && !str_eq(ev->key, S("Delete")))
        return false;
    remove_login(l, row);
    return true;
}

/**
 * Handle an event in about:passwords.
 * @param ev (const LiveEvent*)
 * @return (bool) true: the page has dealt with it
 */
bool passwords_event(const LiveEvent* ev) {
    Element* row       = ev->target ? row_of(ev->target) : NULL;
    const bool editing = row && part_of(row, "edit");
    if (!(editing && str_eq(ev->type, S("keydown"))) && library_event(ev))
        return true;
    Library l;
    bool done = false;
    if (!library_of(ev->page, &l))
        return false;
    if (str_eq(ev->type, S("click")) && ev->act.n) {
        if (row_of(ev->button))
            act_on(&l, ev->act, row_of(ev->button));
        else
            act_on_all(&l, ev->act);
        done = true;
    } else if (str_eq(ev->type, S("input")) && ev->target == l.search) {
        fill(&l, ROWS);
        page_scroll_to(l.page, 0, 0, false);
    } else if (str_eq(ev->type, S("scroll")) &&
               num_data(l.list, "data-next") < (f64)vault_count()) {
        if (library_wants_rows(&l))
            put_rows(&l, ROWS);
    } else if (str_eq(ev->type, S("keydown")) && row)
        done = key(ev, &l, row);
    library_free(&l);
    return done;
}

/**
 * Show what was changed elsewhere, unless a login is being edited here. When the vault was locked
 * meanwhile, the password in the fields is hidden.
 * @param p (Page*)
 * @return (void)
 */
void passwords_refresh(Page* p) {
    Library l;
    if (library_of(p, &l) && num_data(l.list, "data-gen") != vault_gen()) {
        Element* form = part_of(l.list, "edit");
        if (!form)
            library_refill(&l, refill);
        else if (vault_locked())
            show_pass(form, false);
    }
    library_free(&l);
}
