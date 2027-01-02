#include "os.h"
#include "pages_priv.h"
#include "signins.h"
#include "vault.h"
#include "window_priv.h"
#include <stdio.h>

#define NAMED 12

static const CRule look[] = {
    R(SEL(TAG(button)), D(font, KW(inherit)), D(border, NUM(0)), D(color, KW(inherit)),
      D(background_color, KW(transparent))),
    R(SEL(CLASS("btn")), D(font_size, PX(13)), D(padding, PX(5), PX(14)),
      D(background_color, RGB(0x0a6cff)), D(color, RGB(0xffffff))),
    R(SEL(CLASS("seg"), CHILD, TAG(button)), D(font, KW(inherit)), D(font_weight, KW(inherit))),
    R(SEL(CLASS("seg"), CHILD, TAG(button), IS_(hover)),
      D(background_color, LD(0xdfdfe4, 0x36363a))),
    R(SEL(CLASS("seg"), CHILD, TAG(button), CLASS("on")),
      D(background_color, LD(0xffffff, 0x5a5a60)),
      D(box_shadow, PX(0), PX(1), PX(2), RGBA(0, 0, 0, .16))),
    R(SEL(CLASS("sites")), D(display, KW(grid)), D(grid_template_columns, PCT(50), PCT(50)),
      D(max_height, PX(260)), D(overflow_y, KW(auto)), D(margin, PX(12), PX(0)),
      D(padding, PX(6), PX(10)), D(border, HAIR), D(border_radius, PX(8))),
    R(SEL(CLASS("sites"), CHILD, ANY), D(display, KW(flex)), D(align_items, KW(center)),
      D(gap, PX(8)), D(padding, PX(4), PX(4)), D(min_width, PX(0)), D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("sites"), DESC, TAG(input)), D(width, PX(15)), D(height, PX(15)), D(margin, PX(0)),
      D(flex, KW(none))),
    R(SEL(CLASS("hint")), D(color, GREY), D(margin_top, PX(24))),
    R(SEL(CLASS("bad")), D(color, LD(0xb3261e, 0xff8a80))),
    R(SEL(TAG(button), IS_(focus_visible), OR, TAG(input), IS_(focus_visible)),
      D(outline, PX(2), KW(solid), RGB(0x0a6cff)), D(outline_offset, PX(1))),
    M(CM_MAX_W(520), SEL(CLASS("sites")), D(grid_template_columns, PCT(100))),
};

static struct {
    const Page* page;
    int source, profile;
    int space;
    bool some;
    bool ended, undone;
    u8 state;
    const char* bad;
    SigninProfiles profiles;
    SigninSites sites;
    SigninReport report;
} g_ui;

/**
 * Forget what the page was in the middle of.
 * @param page (const Page*) the one that is shown now
 * @return (void)
 */
static void begin_with(const Page* page) {
    signins_profiles_free(&g_ui.profiles);
    signins_sites_free(&g_ui.sites);
    signins_report_free(&g_ui.report);
    memset(&g_ui, 0, sizeof g_ui);
    g_ui.page   = page;
    g_ui.source = g_ui.profile = -1;
    const int here             = app_front() ? app_front()->space : 0;
    g_ui.space                 = space_shut(here) ? -1 : here;
}

/**
 * Append a row with a title and a text below it.
 * @param m (Element*)
 * @param title (Str)
 * @param sub (Str)
 * @return (Element*) the row
 */
static Element* put_row(Element* m, Str title, Str sub) {
    Element *row = add(m, T_div, "set"), *what = say(row, T_span, "what", title);
    if (sub.n)
        say(what, T_span, "sub", sub);
    return row;
}

/**
 * Append one of several choices.
 * @param seg (Element*)
 * @param act (const char*)
 * @param n (int) which one, in data-n
 * @param on (bool)
 * @param title (const char*) of the row, for those who do not see it
 * @param label (Str)
 * @return (void)
 */
static void put_choice(Element* seg, const char* act, int n, bool on, const char* title,
                       Str label) {
    Element* b = put_button(seg, on ? "on" : NULL, act, "");
    Buf name   = {0};
    text(b, label);
    set_data(b, "data-n", "%d", n);
    el_set(b, ATOM("aria-pressed"), on ? S("true") : S("false"));
    buf_printf(&name, "%s: " STR_FMT, tr(title), STR_ARG(tr_text(label)));
    el_set(b, ATOM("aria-label"), buf_str(&name));
    buf_free(&name);
}

/**
 * Append the choice of the space, when there are several that are open.
 * @param m (Element*)
 * @return (void)
 */
static void put_spaces(Element* m) {
    if (space_count() < 2)
        return;
    Buf also = {0}, line = {0};
    if (g_ui.space >= 0)
        jar_names(space_jar(g_ui.space), g_ui.space, &also);
    if (also.n) {
        buf_putc(&also, 0);
        buf_printf(&line, tr("Has the same sign-ins as %s."), also.p);
    }
    Element* seg = add(put_row(m, S("Into the space"), buf_str(&line)), T_div, "seg");
    for (int i = 0; i < space_count(); i++)
        if (!space_shut(i))
            put_choice(seg, "space", i, i == g_ui.space, "Into the space", space_name(i));
    buf_free(&also);
    buf_free(&line);
}

/**
 * Append the choice of the sites.
 * @param m (Element*)
 * @return (void)
 */
static void put_sites(Element* m) {
    Buf n = {0};
    buf_printf(&n, trn(g_ui.sites.n, "%d site has cookies", "%d sites have cookies"),
               (int)g_ui.sites.n);
    Element* seg = add(put_row(m, S("Sites"), buf_str(&n)), T_div, "seg");
    put_choice(seg, "all", 0, !g_ui.some, "Sites", S("All"));
    put_choice(seg, "some", 0, g_ui.some, "Sites", S("Only Some"));
    buf_free(&n);
    if (!g_ui.some)
        return;
    Element* list = add(m, T_div, "sites");
    el_set(list, A_role, S("group"));
    el_set(list, ATOM("aria-label"), tr_text(S("Sites")));
    for (size_t i = 0; i < g_ui.sites.n; i++) {
        Element *label = add(list, T_label, NULL), *in = add(label, T_input, "site");
        el_set(in, A_type, S("checkbox"));
        set_data(in, "data-n", "%d", (int)i);
        if (g_ui.sites.p[i].on)
            el_set(in, A_checked, S(""));
        say(label, T_span, NULL, str_c(g_ui.sites.p[i].name));
    }
}

/**
 * Append why there is nothing to choose from, or why nothing came over.
 * @param m (Element*)
 * @param state (SigninState)
 * @return (void)
 */
static void put_trouble(Element* m, SigninState state) {
    static const char* const why[] = {
        [SIGNINS_OK]      = "",
        [SIGNINS_NONE]    = "No sign-ins were found there.",
        [SIGNINS_DENIED]  = "The system protects these files, and this browser does not have the "
                            "right to read them.",
        [SIGNINS_DAMAGED] = "The file with the cookies is damaged or in a format this browser does "
                            "not know.",
        [SIGNINS_REFUSED] = "The key was not given out, so the cookies stay closed. That is all "
                            "right: nothing was changed.",
        [SIGNINS_NO_KEY]  = "The key for these cookies was not found, or it does not fit. Open the "
                            "other browser once and try again.",
        [SIGNINS_NO_SPACE] = "This space is locked. Unlock it, or choose another one."};
    el_set(say(m, T_p, "bad", str_c(why[state])), A_role, S("alert"));
    if (state != SIGNINS_DENIED || !os_brand.meta_keys)
        return;
    say(m, T_p, NULL,
        S("To let this browser read them, open System Settings > Privacy & Security > "
          "Full Disk Access, turn it on for " APP_NAME ", and open " APP_NAME
          " again. You can turn it off afterwards."));
    put_button(add(m, T_p, "buttons"), "btn alt", "access", "Open System Settings");
}

/**
 * Append what is chosen below the browser: profile, space, sites, and the button.
 * @param m (Element*)
 * @return (void)
 */
static void put_rest(Element* m) {
    if (!signins_possible(g_ui.source)) {
        Buf b = {0};
        buf_printf(
            &b,
            tr("On this system, this browser cannot open the cookies of %s: they are locked with a "
               "key that it does not get. Sign in here once instead."),
            import_source(g_ui.source));
        say(m, T_p, NULL, buf_str(&b));
        buf_free(&b);
        return;
    }
    if (g_ui.profiles.n > 1) {
        Element* seg = add(put_row(m, S("Profile"), S("")), T_div, "seg");
        for (size_t i = 0; i < g_ui.profiles.n; i++)
            put_choice(seg, "profile", (int)i, (int)i == g_ui.profile, "Profile",
                       str_c(g_ui.profiles.p[i].name));
        if (g_ui.profile < 0)
            return;
    }
    if (g_ui.state != SIGNINS_OK) {
        put_trouble(m, g_ui.state);
        return;
    }
    put_spaces(m);
    put_sites(m);
    const char* keeper = signins_keeper(g_ui.source);
    if (keeper) {
        Buf b = {0};
        if (secret_cookie_rounds() == 1)
            buf_printf(&b,
                       tr("The key for some of these cookies is in your keyring, as \"%s\". With "
                          "Bring Over you agree that " APP_NAME " reads it there. The keyring may "
                          "ask you to unlock it; if it says no, nothing is taken over."),
                       keeper);
        else
            buf_printf(&b,
                       tr("macOS will ask you whether " APP_NAME
                          " may use \"%s\", the key for these "
                          "cookies. \"Allow\" is enough. If you say no, nothing is taken over."),
                       keeper);
        say(m, T_p, "hint", buf_str(&b));
        buf_free(&b);
    }
    if (g_ui.bad)
        el_set(say(m, T_p, "bad", str_c(g_ui.bad)), A_role, S("alert"));
    put_button(add(m, T_p, "buttons"), "btn", "bring", "Bring Over");
}

/**
 * Append a line of the report with the names of sites.
 * @param m (Element*)
 * @param title (Str)
 * @param sites (const ImportNames*)
 * @return (void)
 */
static void put_names(Element* m, Str title, const ImportNames* sites) {
    Buf b = {0};
    for (size_t i = 0; i < sites->n && i < NAMED; i++)
        buf_printf(&b, "%s%s", i ? ", " : "", sites->p[i]);
    if (sites->n > NAMED)
        buf_printf(&b, tr(" and %d more"), (int)(sites->n - NAMED));
    put_row(m, title, buf_str(&b));
    buf_free(&b);
}

/**
 * Append what became of the sites.
 * @param m (Element*)
 * @return (void)
 */
static void put_report(Element* m) {
    static const char* const why[SIGNIN__N] = {
        [SIGNIN_NEWER]   = "Left as they are: you used them here since",
        [SIGNIN_BOUND]   = "Bound to the other browser: sign in here once",
        [SIGNIN_GUARD]   = "Proof of a passed check stays there: the site may check you again",
        [SIGNIN_CLOSED]  = "Could not be decrypted",
        [SIGNIN_APART]   = "Left in containers of the other browser",
        [SIGNIN_FULL]    = "Left out: there is no room for more cookies",
        [SIGNIN_TRACKER] = "Left out: they only follow you across sites",
        [SIGNIN_THIRD]   = "Left out: they belong to frames in other sites",
        [SIGNIN_ENDED]   = "Left out: they have ended",
        [SIGNIN_BAD]     = "Left out: no site can have set them like that"};
    const SigninReport* r = &g_ui.report;
    const size_t n        = r->sites[SIGNIN_TAKEN].n;
    Buf b                 = {0};
    say(m, T_h1, NULL, n ? S("Sign-ins Brought Over") : S("No Sign-ins Were Brought Over"));
    if (r->state != SIGNINS_OK)
        put_trouble(m, r->state);
    if (n) {
        say(m, T_p, "dim",
            S("The other browser keeps its own. Where a site finds something odd about it, it asks "
              "you to sign in again. Signing out in one of the two may sign you out in both."));
        buf_printf(&b, trn(n, "%d site is here", "%d sites are here"), (int)n);
        put_names(m, buf_str(&b), &r->sites[SIGNIN_TAKEN]);
        buf_free(&b);
    }
    for (int k = SIGNIN_TAKEN + 1; k < SIGNIN__N; k++)
        if (r->sites[k].n)
            put_names(m, tr_text(str_c(why[k])), &r->sites[k]);
    if (r->damaged && r->state == SIGNINS_OK)
        say(m, T_p, "dim", S("A file is damaged or protected, so part of it is missing here."));
    Element* row = add(m, T_p, "buttons");
    if (n)
        put_button(row, "btn alt", "undo", "Undo");
    put_button(row, "btn alt", "back", n ? "Bring More" : "Back");
}

/**
 * Fill the page.
 * @param m (Element*) its main, empty
 * @return (void)
 */
static void fill(Element* m) {
    if (g_ui.ended) {
        put_report(m);
        return;
    }
    say(m, T_h1, NULL, S("Sign-ins From Another Browser"));
    if (g_ui.undone)
        el_set(say(m, T_p, NULL, S("Taken back. What was here before is as it was.")), A_role,
               S("status"));
    if (g_ui.bad && g_ui.source < 0)
        el_set(say(m, T_p, "bad", str_c(g_ui.bad)), A_role, S("alert"));
    say(m, T_p, "dim",
        S("Sites know you by their cookies. This copies them out of the other browser, so that you "
          "stay signed in. They are as sensitive as passwords: whoever has them is you to those "
          "sites. They stay on this computer: this browser puts them into no backup of its own and "
          "no sync."));
    Element* seg = NULL;
    for (int i = 0; import_source(i); i++) {
        if (!import_installed(i))
            continue;
        if (!seg)
            seg = add(put_row(m, S("From"), S("")), T_div, "seg");
        put_choice(seg, "from", i, i == g_ui.source, "From", str_c(import_source(i)));
    }
    if (!seg)
        say(m, T_p, NULL, S("No other browser was found on this computer."));
    if (g_ui.source >= 0)
        put_rest(m);
}

/**
 * Choose a profile and look which sites it has.
 * @param i (int)
 * @return (void)
 */
static void choose_profile(int i) {
    if (i < 0 || i >= (int)g_ui.profiles.n)
        return;
    signins_sites_free(&g_ui.sites);
    g_ui.some    = false;
    g_ui.profile = i;
    g_ui.state   = signins_look(g_ui.source, &g_ui.profiles.p[i], &g_ui.sites);
}

/**
 * Choose a browser and look which profiles it has.
 * @param i (int)
 * @return (void)
 */
static void choose_source(int i) {
    if (!import_installed(i))
        return;
    signins_profiles_free(&g_ui.profiles);
    signins_sites_free(&g_ui.sites);
    g_ui.source  = i;
    g_ui.profile = -1;
    g_ui.some    = false;
    if (!signins_possible(i))
        return;
    const bool may = signins_profiles(i, &g_ui.profiles);
    g_ui.state     = may ? SIGNINS_NONE : SIGNINS_DENIED;
    if (g_ui.profiles.n == 1)
        choose_profile(0);
}

/**
 * Note which sites are ticked.
 * @param m (Element*)
 * @return (size_t) how many
 */
static size_t take_ticks(Element* m) {
    size_t n = 0;
    for (Node* k = &m->n; k; k = node_next(k, &m->n)) {
        if (!el_is(k, T_input))
            continue;
        const size_t i = (size_t)num_data((Element*)k, "data-n");
        if (i < g_ui.sites.n)
            n += g_ui.sites.p[i].on = control_checked((Element*)k);
    }
    return n;
}

/**
 * Take over what was chosen.
 * @param ticked (size_t) sites
 * @return (void)
 */
static void bring(size_t ticked) {
    if (g_ui.profile < 0)
        return;
    if (g_ui.some && !ticked) {
        g_ui.bad = "Tick at least one site.";
        return;
    }
    if (g_ui.space < 0) {
        g_ui.bad = "Choose a space that is not locked.";
        return;
    }
    signins_report_free(&g_ui.report);
    signins_bring(g_ui.source, &g_ui.profiles.p[g_ui.profile], g_ui.some ? &g_ui.sites : NULL,
                  g_ui.space, &g_ui.report);
    g_ui.ended = true;
}

/**
 * Build the page again and keep the focus where it was.
 * @param p (Page*)
 * @param act (Str) the action whose button had it
 * @param n (int) and its number
 * @return (void)
 */
static void again(Page* p, Str act, int n) {
    Element *m = page_main(p), *to = NULL;
    if (!m)
        return;
    while (m->n.first)
        node_remove(m->n.first);
    fill(m);
    for (Node* k = &m->n; k && !to; k = node_next(k, &m->n))
        if (el_is(k, T_button) && str_eq(get_data((Element*)k, "data-do"), act) &&
            (int)num_data((Element*)k, "data-n") == n)
            to = (Element*)k;

    for (Node* k = &m->n; k && (!to || g_ui.ended); k = node_next(k, &m->n))
        if (el_is(k, T_button))
            to = (Element*)k;
    if (to)
        page_set_focus(p, to, false);
}

/**
 * Handle an event in about:signins.
 * @param ev (const LiveEvent*)
 * @return (bool) true: the page has dealt with it
 */
bool signins_event(const LiveEvent* ev) {
    Element* m = page_main(ev->page);
    if (!m || !str_eq(ev->type, S("click")) || !ev->act.n || !ev->button)
        return false;
    if (g_ui.page != ev->page)
        begin_with(ev->page);
    char* what          = str_dupz(ev->act);
    const Str act       = str_c(what);
    const int n         = (int)num_data(ev->button, "data-n");
    const size_t ticked = take_ticks(m);
    g_ui.bad            = NULL;
    g_ui.undone         = false;
    if (str_eq(act, S("from")))
        choose_source(n);
    else if (str_eq(act, S("profile")))
        choose_profile(n);
    else if (str_eq(act, S("space")))
        g_ui.space = n >= 0 && n < space_count() && !space_shut(n) ? n : -1;
    else if (str_eq(act, S("all")) || str_eq(act, S("some")))
        g_ui.some = act.p[0] == 's';
    else if (str_eq(act, S("bring")))
        bring(ticked);
    else if (str_eq(act, S("access")))
        plat_privacy_settings();
    else if (str_eq(act, S("undo"))) {
        const bool ok = signins_undo();
        begin_with(ev->page);
        g_ui.undone = ok;
        g_ui.bad    = ok ? NULL : "It is too late to take that back.";
    } else if (str_eq(act, S("back")))
        g_ui.ended = false;
    again(ev->page, act, n);
    free(what);
    return true;
}

/**
 * Do nothing: what the page shows changes only by what is done in it.
 * @param p (Page*)
 * @return (void)
 */
void signins_refresh(Page* p) {}

/**
 * Build about:signins.
 * @param q (const Query*)
 * @param act (bool) the URL is from a page of ours, which may have chosen the browser
 * @param o (Doc*)
 * @return (void)
 */
void page_signins(const Query* q, bool act, Doc* o) {
    begin_with(o->page);
    const Str from = query_get(q, "from");
    if (act && from.n)
        choose_source(atoi(from.p));
    o->more  = look;
    o->nmore = ARRAY_LEN(look);
    fill(page_head(o, S("Sign-ins")));
    library_listen(o->page, LIB_SIGNINS);
}
