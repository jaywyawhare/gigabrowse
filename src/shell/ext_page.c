#include "ext.h"
#include "native.h"
#include "pages_priv.h"
#include <stdio.h>

static const CRule rules[] = {
    R(SEL(CLASS("lead")), D(display, KW(flex)), D(gap, PX(14)), D(align_items, KW(center))),
    R(SEL(CLASS("ext")), D(padding, PX(18), PX(0)), D(border_bottom, HAIR)),
    R(SEL(TAG(h1), ADJ, CLASS("ext")), D(border_top, HAIR)),
    R(SEL(CLASS("lead"), DESC, TAG(img)), D(flex, KW(none)), D(width, PX(32)), D(height, PX(32)),
      D(border_radius, PX(7))),
    R(SEL(CLASS("lead"), DESC, CLASS("words")), D(flex, NUM(1)), D(min_width, PX(0)),
      D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("name")), D(font_weight, NUM(600))),
    R(SEL(CLASS("more")), D(margin, PX(10), PX(0), PX(0)), D(margin_inline_start, PX(46)),
      D(font_size, PX(13)), D(text_decoration, KW(none))),
    R(SEL(CLASS("more"), DESC, TAG(ul), OR, CLASS("asks")), D(margin, PX(4), PX(0), PX(8)),
      D(padding, PX(0)), D(padding_inline_start, PX(18)), D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("asks")), D(margin, PX(4), PX(0), PX(16)), D(line_height, NUM(1.7))),
    R(SEL(TAG(summary)), D(color, GREY), D(cursor, KW(default)), D(padding, PX(3), PX(0))),
    R(SEL(CLASS("sites")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(6)),
      D(margin, PX(8), PX(0)), D(align_items, KW(center))),
    R(SEL(CLASS("chip")), D(padding, PX(2), PX(10)), D(border_radius, PX(6)),
      D(background_color, LD(0xececf0, 0x2f2f33)), D(overflow_wrap, KW(anywhere))),
    R(SEL(TAG(a), CLASS("chip"), IS_(hover)), D(background_color, LD(0xdedee3, 0x3d3d42))),
    R(SEL(CLASS("row")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(4), PX(18)),
      D(margin_top, PX(10))),
    R(SEL(CLASS("both")), D(border, PX(1), KW(solid), LD(0xdedee3, 0x3d3d42)),
      D(border_radius, PX(12)), D(padding, PX(4), PX(18)), D(margin, PX(18), PX(0))),
    R(SEL(CLASS("both"), DESC, CLASS("lead")), D(padding, PX(14), PX(0))),
    R(SEL(CLASS("lead"), ADJ, CLASS("lead")), D(border_top, HAIR)),
    R(SEL(CLASS("role")), D(flex, KW(none)), D(width, PX(76)), D(color, GREY),
      D(font_size, PX(13))),
    R(SEL(CLASS("bad")), D(color, LD(0xb3261e, 0xff8a80)), D(overflow_wrap, KW(anywhere))),
};

enum { SITES_SHOWN = 40, OFFERS = 6, LINES_MAX = 12 };

/**
 * Append a line.
 * @param out (ExtLines*)
 * @param s (const char*)
 * @return (void)
 */
static void line(ExtLines* out, const char* s) { vec_push(out, str_dupz(str_c(tr(s)))); }

/**
 * Append what hosts mean: all websites, or a list of some.
 * @param hosts (const ExtPatterns*)
 * @param out (ExtLines*)
 * @return (void)
 */
static void host_words(const ExtPatterns* hosts, ExtLines* out) {
    Buf b      = {0};
    Str had[8] = {0};
    int n = 0, more = 0;
    for (size_t i = 0; i < hosts->n; i++) {
        const ExtPattern* p = &hosts->p[i];
        if (pattern_everywhere(p)) {
            line(out, "Read and change everything on all websites, what you type there included");
            return;
        }
        bool known = !p->host.n;
        for (int k = 0; k < n; k++)
            known |= str_eq(had[k], p->host);
        if (known)
            continue;
        if (n == ARRAY_LEN(had))
            more++;
        else
            had[n++] = p->host;
    }
    if (!n)
        return;
    buf_puts(&b, tr_text(S("Read and change everything on ")));
    for (int k = 0; k < n; k++) {
        buf_puts(&b, !k ? S("") : k + 1 == n && !more ? tr_text(S(" and ")) : S(", "));
        buf_puts(&b, str_cut(had[k], 80));
    }
    if (more)
        buf_printf(&b, trn((u64)more, " and %d more site", " and %d more sites"), more);
    vec_push(out, str_dupz(buf_str(&b)));
    buf_free(&b);
}

/**
 * Say in plain words what permissions and hosts allow, the gravest first.
 * @param perms (u64) EPB_ bits
 * @param hosts (const ExtPatterns*)
 * @param out (ExtLines*) gets a line for each
 * @return (void)
 */
void ext_words(u64 perms, const ExtPatterns* hosts, ExtLines* out) {
    static const struct {
        u64 perm;
        const char* words;
    } table[] = {
        {EPB(WEB_BLOCKING), "Stop, redirect or change what these pages load"},
        {EPB(WEB_REQUEST), "See the address of everything that these pages load"},
        {EPB(COOKIES), "Read and change the cookies of these sites, which keep you signed in"},
        {EPB(NATIVE), "Talk with apps on this computer that know it, once you allow each of them"},
        {EPB(HISTORY), "Read your browsing history and delete from it"},
        {EPB(TABS) | EPB(WEB_NAV), "See the addresses and titles of your open tabs"},
        {EPB(CLIP_READ), "Read what you have copied"},
        {EPB(BOOKMARKS), "Read your bookmarks and add new ones"},
        {EPB(SESSIONS), "See the tabs you closed and open them again"},
        {EPB(TOP_SITES), "See which sites you visit most"},
        {EPB(DOWNLOADS), "Save files in your downloads folder"},
        {EPB(DNR) | EPB(DNR_HOSTS), "Block or redirect requests by rules, without seeing them"},
        {EPB(ACTIVE_TAB), "See the page you are on when you click its button"},
        {EPB(NOTIFY), "Show messages"},
        {EPB(CLIP_WRITE), "Put something on the clipboard"},
        {EPB(IDLE), "Notice when you are away from the computer"},
    };

    host_words(hosts, out);
    for (size_t i = 0; i < ARRAY_LEN(table); i++)
        if (perms & table[i].perm)
            line(out, table[i].words);
}

/**
 * Free lines.
 * @param l (ExtLines*)
 * @return (void)
 */
static void lines_free(ExtLines* l) {
    for (size_t i = 0; i < l->n; i++)
        free(l->p[i]);
    vec_free(l);
}

/**
 * Append a list of what is allowed.
 * @param parent (Element*)
 * @param cls (const char*) or NULL
 * @param perms (u64)
 * @param m (const ExtManifest*) or NULL; also counts where its scripts go
 * @param hosts (const ExtPatterns*)
 * @return (void)
 */
static void say_words(Element* parent, const char* cls, u64 perms, const ExtManifest* m,
                      const ExtPatterns* hosts) {
    ExtPatterns all = {0};
    ExtLines l      = {0};
    for (size_t i = 0; i < hosts->n; i++)
        vec_push(&all, hosts->p[i]);
    for (size_t i = 0; m && i < m->scripts.n; i++)
        for (size_t k = 0; k < m->scripts.p[i].matches.n; k++)
            vec_push(&all, m->scripts.p[i].matches.p[k]);
    ext_words(perms, &all, &l);
    if (!l.n)
        line(&l, "Nothing about you or the pages you visit");
    Element* ul = add(parent, T_ul, cls);
    for (size_t i = 0; i < l.n; i++)
        say(ul, T_li, NULL, str_c(l.p[i]));
    vec_free(&all);
    lines_free(&l);
}

/**
 * Say which permissions an extension wants that do not exist here.
 * @param parent (Element*)
 * @param m (const ExtManifest*)
 * @return (void)
 */
static void say_unknown(Element* parent, const ExtManifest* m) {
    static const u64 missing = EPB(SIDE_PANEL) | EPB(USER_SCRIPTS);
    Buf b                    = {0};
    int n                    = 0;
    for (int p = 0; p < EP__N; p++)
        if (m->perms & missing & EPB_OF(p))
            buf_printf(&b, "%s%s", n++ ? ", " : "", perm_name((ExtPerm)p));
    for (size_t i = 0; i < m->unknown.n && n < LINES_MAX; i++)
        buf_printf(&b, "%s" STR_FMT, n++ ? ", " : "", STR_ARG(str_cut(m->unknown.p[i], 60)));
    if (n) {
        Element* p =
            say(parent, T_p, "dim sub", S("Not available here, so parts of it may not work: "));
        text(p, buf_str(&b));
    }
    buf_free(&b);
}

/**
 * Append a link that does something with an extension and stays on the page.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param key (const char*) what to do
 * @param e (const Ext*)
 * @param keep (Str) more parameters
 * @param label (Str)
 * @return (Element*)
 */
static Element* deed(Element* parent, const char* cls, const char* key, const Ext* e, Str keep,
                     Str label) {
    Element* a = act_link(parent, cls, "extensions", key, str_c(e->id), keep);
    text(a, label);
    Buf name = {0};
    buf_puts(&name, tr_text(label));
    buf_puts(&name, S(", "));
    buf_puts(&name, e->m->name);
    el_set(a, ATOM("aria-label"), buf_str(&name));
    buf_free(&name);
    return a;
}

/**
 * Append one of two choices: bold when it is on, else a link.
 * @param seg (Element*)
 * @param key (const char*)
 * @param e (const Ext*)
 * @param on (bool)
 * @param label (Str)
 * @return (void)
 */
static void either(Element* seg, const char* key, const Ext* e, bool on, Str label) {
    if (on)
        say(seg, T_b, NULL, label);
    else
        deed(seg, NULL, key, e, S(""), label);
}

/**
 * Append the picture, name and description of a package.
 * @param parent (Element*)
 * @param icon (const Surface*) or NULL
 * @param m (const ExtManifest*)
 * @param proven (bool)
 * @return (Element*) the row, for a switch at its end
 */
static Element* say_name(Element* parent, const Surface* icon, const ExtManifest* m, bool proven) {
    Buf b        = {0};
    Element* row = add(parent, T_div, "lead");
    surface_url(icon, &b);
    if (b.n)
        image(row, NULL, buf_str(&b));
    b.n            = 0;
    Element* words = add(row, T_div, "words");
    say(say(words, T_span, "name", S("")), T_bdi, NULL, str_cut(m->name, 80));
    buf_printf(&b, " " STR_FMT "%s", STR_ARG(str_cut(m->number, 20)),
               proven ? tr(" \xC2\xB7 signature checked") : "");
    say(words, T_span, "dim", buf_str(&b));
    if (m->about.n)
        say(say(words, T_span, "sub", S("")), T_bdi, NULL, str_cut(m->about, 200));
    buf_free(&b);
    return row;
}

/**
 * Append the sites of the open tabs that an extension could be told about, as links.
 * @param row (Element*)
 * @param e (const Ext*)
 * @return (void)
 */
static void offer_sites(Element* row, const Ext* e) {
    int n = 0;
    Str had[OFFERS];
    for (size_t i = 0; i < app.wins.n; i++)
        for (size_t k = 0; k < app.wins.p[i]->tabs.n && n < OFFERS; k++) {
            Str url = str_c(app.wins.p[i]->tabs.p[k]->url), host = url_host_of(url);
            bool known = !ext_knows(app.wins.p[i]->tabs.p[k]) || !str_starts(url, S("http")) ||
                         !host.n || ext_allowed(e, url) == e->only;
            for (int j = 0; j < n; j++)
                known |= str_eq(had[j], host);
            if (known)
                continue;
            had[n++]  = host;
            Buf label = {0}, keep = {0};
            buf_puts(&label, S("+ "));
            buf_puts(&label, str_cut(host, 80));
            buf_puts(&keep, S("host="));
            url_percent_encode(host, "component", &keep);
            deed(row, "chip dim", "list", e, buf_str(&keep), buf_str(&label));
            buf_free(&label);
            buf_free(&keep);
        }
}

/**
 * Append where an extension works: everywhere but for some sites, or on some only.
 * @param more (Element*)
 * @param e (const Ext*)
 * @return (void)
 */
static void say_sites(Element* more, const Ext* e) {
    Element* seg = add(add(more, T_div, "row"), T_div, "seg");
    either(seg, "all", e, !e->only, S("On All Sites It Asks For"));
    either(seg, "some", e, e->only, S("Only on Sites I Choose"));
    Element* row = add(more, T_div, "sites");
    if (e->sites.n || e->only)
        say(row, T_span, "dim", e->only ? S("Works on:") : S("But not on:"));
    for (size_t i = 0; i < e->sites.n && i < SITES_SHOWN; i++) {
        Buf label = {0}, keep = {0};
        buf_puts(&label, str_cut(str_c(e->sites.p[i]), 80));
        buf_puts(&label, S(" \xC3\x97"));
        buf_puts(&keep, S("host="));
        url_percent_encode(str_c(e->sites.p[i]), "component", &keep);
        Element* a = deed(row, "chip", "unlist", e, buf_str(&keep), buf_str(&label));
        el_set(a, A_title, tr_text(S("Take it off this list")));
        buf_free(&label);
        buf_free(&keep);
    }
    if (e->only && !e->sites.n)
        say(row, T_span, NULL, S("no site yet"));
    if (e->only)
        offer_sites(row, e);
    say(more, T_p, "dim sub",
        e->only ? S("To add another site, open it and right-click the button of the extension.")
                : S("To keep it off a site, open that site and right-click the button of the "
                    "extension."));
}

/**
 * Append the programs that an extension wanted to talk with, and what the user has said to that.
 * @param more (Element*)
 * @param e (const Ext*)
 * @return (void)
 */
static void say_apps(Element* more, const Ext* e) {
    if (!e->apps.n)
        return;
    Element* box = add(more, T_details, NULL);
    el_set(box, A_open, S(""));
    say(box, T_summary, NULL, S("Apps it talks with"));
    for (size_t i = 0; i < e->apps.n; i++) {
        const ExtApp* a = &e->apps.p[i];
        Element* row    = add(box, T_div, "row");
        Element* words  = add(row, T_div, "words");
        say(words, T_span, NULL, str_c(a->name));
        say(words, T_span, "sub", str_c(a->program));
        Element* seg = add(row, T_div, "seg");
        Buf keep     = {0};
        buf_puts(&keep, S("name="));
        url_percent_encode(str_c(a->name), "component", &keep);
        for (int yes = 1; yes >= 0; yes--) {
            const Str label = yes ? S("Allowed") : S("Not Allowed");
            if (a->yes == yes)
                say(seg, T_b, NULL, label);
            else
                deed(seg, NULL, yes ? "talk" : "hush", e, buf_str(&keep), label);
        }
        buf_free(&keep);
    }
}

/**
 * Append an extension with all that can be done about it.
 * @param main (Element*)
 * @param e (Ext*)
 * @return (void)
 */
static void say_ext(Element* main, Ext* e) {
    Element* box  = add(main, T_div, "ext");
    Surface* icon = ext_picture(e->pack, e->m);
    Element* seg  = add(say_name(box, icon, e->m, e->proven), T_div, "seg");
    if (icon)
        surface_free(icon);
    either(seg, "on", e, e->on, S("On"));
    either(seg, "off", e, !e->on, S("Off"));
    Element* more = add(box, T_div, "more");
    if (e->path)
        say(more, T_div, "dim", str_c(e->path));
    if (e->note)
        say(more, T_div, "bad", str_c(e->note));
    Element* what = add(more, T_details, NULL);
    say(what, T_summary, NULL, S("What it may do"));
    say_words(what, NULL, atomic_load(&e->sh->perms), e->m, &e->hosts);
    say_unknown(what, e->m);
    Element* where = add(more, T_details, NULL);
    if (e->only || e->sites.n)
        el_set(where, A_open, S(""));
    say(where, T_summary, NULL, S("Where it works"));
    say_sites(where, e);
    say_apps(more, e);
    Element* row = add(more, T_div, "row");
    if (e->on && e->m->options.n)
        deed(row, "act", "options", e, S(""), S("Options"));
    if (e->path)
        deed(row, "act", "reload", e, S(""), S("Reload From Folder"));
    deed(row, "act", "remove", e, S(""), S("Remove\xE2\x80\xA6"));
}

static struct {
    ExtDraft* draft;
    char* path;
    u32 number;
} pending;

/**
 * Forget the package that was asked about.
 * @return (void)
 */
void ext_page_end(void) {
    draft_free(pending.draft);
    free(pending.path);
    pending.draft = NULL;
    pending.path  = NULL;
}

/**
 * Append a pair of buttons: one that does it, and one that goes back to the list.
 * @param main (Element*)
 * @param key (const char*)
 * @param value (Str)
 * @param yes (const char*)
 * @param no (const char*)
 * @return (void)
 */
static void ask(Element* main, const char* key, Str value, const char* yes, const char* no) {
    Element* b = add(main, T_div, "buttons");
    text(act_link(b, "btn", "extensions", key, value, S("")), str_c(yes));
    text(act_link(b, "btn alt", "extensions", "no", str_c(key), S("")), str_c(no));
}

/**
 * Show a package with what it wants, and ask whether to install it.
 * @param path (Str)
 * @param o (Doc*)
 * @return (void)
 */
static void page_draft(Str path, Doc* o) {
    const char* why = NULL;
    ext_page_end();
    pending.path  = str_dupz(path);
    pending.draft = path.n && path.p[0] == '/' ? draft_open(pending.path, &why) : NULL;
    pending.number++;
    Element* main = page_head(o, S("Add an Extension"));
    if (!pending.draft) {
        say(main, T_h1, NULL, S("This extension cannot be added"));
        say(main, T_p, NULL, str_c(why ? why : "There is no such file."));
        say(main, T_p, "dim", path);
        link_to(add(main, T_div, "buttons"), "btn alt", S("about:extensions"), S("Extensions"));
        return;
    }
    const ExtDraft* d = pending.draft;
    const Ext* old    = ext_find(str_c(d->id));
    say(main, T_h1, NULL, old ? S("Replace this extension?") : S("Add this extension?"));
    Surface* icon = ext_picture(d->pack, &d->sh->m);
    say_name(add(main, T_div, "ext"), icon, &d->sh->m, d->proven);
    if (icon)
        surface_free(icon);
    say(main, T_h2, NULL, S("It will be able to"));
    say_words(main, "asks", d->sh->m.perms, &d->sh->m, &d->sh->m.hosts);
    if (d->sh->m.optional || d->sh->m.optional_hosts.n)
        say(main, T_p, "dim sub", S("It may ask you for more later."));
    say_unknown(main, &d->sh->m);
    if (old) {
        Buf b = {0};
        buf_printf(&b,
                   tr("Version " STR_FMT " is here now. What it has stored stays. It works on the "
                      "same sites as before."),
                   STR_ARG(str_cut(old->m->number, 20)));
        say(main, T_p, "dim sub", buf_str(&b));
        buf_free(&b);
    }
    if (!d->proven)
        say(main, T_p, "dim sub",
            S("This package has no signature, so nobody vouches that it is what it says. Add it "
              "only if you got it from the people who make it."));
    char n[16];
    snprintf(n, sizeof n, "%u", pending.number);
    ask(main, "install", str_c(n), old ? "Replace" : "Add Extension", "Cancel");
}

/**
 * Ask about more permissions, as an extension wants it.
 * @param o (Doc*)
 * @return (bool) false when none does any more
 */
static bool page_asks(Doc* o) {
    u64 perms;
    ExtPatterns hosts = {0};
    Ext* e            = ext_asking(&perms, &hosts);
    if (e) {
        char n[16];
        Element* main = page_head(o, S("An Extension Asks"));
        say(main, T_h1, NULL, S("Allow this extension more?"));
        Surface* icon = ext_picture(e->pack, e->m);
        say_name(add(main, T_div, "ext"), icon, e->m, e->proven);
        if (icon)
            surface_free(icon);
        say(main, T_h2, NULL, S("It asks to"));
        say_words(main, "asks", perms, NULL, &hosts);
        snprintf(n, sizeof n, "%u", ext_ask_number());
        ask(main, "allow", str_c(n), "Allow", "Don\xE2\x80\x99t Allow");
    }
    vec_free(&hosts);
    return e != NULL;
}

/**
 * Ask whether an extension may talk with a program, on a card that names both.
 * @param o (Doc*)
 * @return (bool) false when none wants to any more
 */
static bool page_app(Doc* o) {
    const NativeApp* prog;
    u32 number;
    char n[16];
    Ext* e = native_asking(&prog, &number);
    if (!e)
        return false;
    Element* main = page_head(o, S("An Extension Asks"));
    say(main, T_h1, NULL, S("Let this extension talk with an app?"));
    Element* both = add(main, T_div, "both");
    Surface* icon = ext_picture(e->pack, e->m);
    Element* row  = say_name(both, icon, e->m, e->proven);
    if (icon)
        surface_free(icon);
    node_insert(&row->n, &say(row, T_span, "role", S("Extension"))->n, row->n.first);
    row = add(both, T_div, "lead");
    say(row, T_span, "role", S("App"));
    Element* words = add(row, T_div, "words");
    say(words, T_span, "name", str_c(prog->name));
    if (*prog->about)
        say(say(words, T_span, "sub", S("")), T_bdi, NULL, str_c(prog->about));
    say(words, T_span, "sub", str_c(prog->program));
    say(main, T_p, NULL,
        S("The app is a program on this computer. It runs outside the browser with all your "
          "rights, and gets whatever the extension sends it. Allow this if you installed both and "
          "want them to work together, such as a password manager and its extension."));
    if (!e->proven)
        say(main, T_p, "bad",
            S("The package of this extension has no signature: nobody vouches that it is what it "
              "says."));
    say(main, T_p, "dim sub", S("You can change this at any time under Extensions."));
    snprintf(n, sizeof n, "%u", number);
    ask(main, "app", str_c(n), "Allow", "Don\xE2\x80\x99t Allow");
    return true;
}

/**
 * Ask whether to remove an extension.
 * @param e (const Ext*)
 * @param o (Doc*)
 * @return (void)
 */
static void page_remove(const Ext* e, Doc* o) {
    Element* main = page_head(o, S("Remove an Extension"));
    say(main, T_h1, NULL, S("Remove this extension?"));
    Surface* icon = ext_picture(e->pack, e->m);
    say_name(add(main, T_div, "ext"), icon, e->m, e->proven);
    if (icon)
        surface_free(icon);
    say(add(main, T_div, "after"), T_p, NULL,
        e->path ? S("Its settings and all it has stored are deleted. Its folder stays.")
                : S("Its settings and all it has stored are deleted."));
    ask(main, "gone", str_c(e->id), "Remove", "Keep");
}

/**
 * Show a chosen file or folder in the tab that is in front.
 * @param ud (void*)
 * @param path (Str)
 * @return (void)
 */
static void chosen(void* ud, Str path) {
    Buf u = {0};
    buf_puts(&u, S("about:extensions?file="));
    url_percent_encode(path, "component", &u);
    if (app.wins.n)
        win_navigate(app_front(), buf_str(&u));
    buf_free(&u);
}

static struct {
    bool file, folder;
    char options[33];
} soon;

/**
 * Do what a link asked for that has to wait until no page is being built.
 * @return (void)
 */
void ext_page_pump(void) {
    if (!soon.file && !soon.folder && !soon.options[0])
        return;
    const bool file = soon.file, folder = soon.folder;
    Ext* e = ext_find(str_c(soon.options));
    memset(&soon, 0, sizeof soon);
    if (e)
        ext_open_options(e);
    else if ((file || folder) && app.wins.n)
        plat_open_panel(app_front(), false, folder, file ? S(".crx,.zip") : S(""), chosen, NULL);
}

/**
 * Change where an extension works.
 * @param e (Ext*)
 * @param only (bool) on chosen sites only
 * @return (void)
 */
static void set_only(Ext* e, bool only) {
    if (e->only == only)
        return;
    for (size_t i = 0; i < e->sites.n; i++)
        free(e->sites.p[i]);
    e->sites.n = 0;
    e->only    = only;
    ext_save(e);
    ext_changed();
}

/**
 * Carry out what a link of the page says about an extension.
 * @param q (const Query*)
 * @return (void)
 */
static void run_deed(const Query* q) {
    static const char* const keys[] = {"on",      "off",    "all",  "some", "list", "unlist",
                                       "options", "reload", "gone", "talk", "hush"};
    size_t k                        = 0;
    Ext* e                          = NULL;
    while (k < ARRAY_LEN(keys) && !(e = ext_find(query_get(q, keys[k]))))
        k++;
    Str host        = query_get(q, "host");
    const char* why = NULL;
    if (!e)
        return;
    if (k < 2)
        ext_switch(e, k == 0);
    else if (k < 4)
        set_only(e, k == 3);
    else if (k == 4 || k == 5)
        ext_site_set(e, host, (k == 4) == e->only);
    else if (k == 6)
        memcpy(soon.options, e->id, sizeof soon.options);
    else if (k == 7) {
        ext_reload(e, &why);
        if (why) {
            free(e->note);
            e->note = str_dupz(str_c(why));
        }
    } else if (k == 8)
        ext_remove(e);
    else
        native_allow(e, query_get(q, "name"), k == 9);
    plat_wake();
}

/**
 * Install the package that the user agreed to, if it is still the one the page was about.
 * @param number (Str)
 * @param why (const char**)
 * @return (void)
 */
static void run_install(Str number, const char** why) {
    char now[16];
    snprintf(now, sizeof now, "%u", pending.number);
    if (!pending.draft || !str_eq(number, str_c(now)))
        *why = "Nothing was added: another package was opened meanwhile.";
    else {
        ExtDraft* d   = pending.draft;
        pending.draft = NULL;
        draft_install(d, why);
    }
    ext_page_end();
}

/**
 * Build the list of extensions.
 * @param o (Doc*)
 * @param why (const char*) what went wrong just now, or NULL
 * @return (void)
 */
static void page_list(Doc* o, const char* why) {
    Element* main = page_head(o, S("Extensions"));
    say(main, T_h1, NULL, S("Extensions"));
    if (why)
        say(main, T_p, "bad", str_c(why));
    for (size_t i = 0; i < exts.n; i++)
        say_ext(main, exts.p[i]);
    if (!exts.n)
        say(main, T_p, NULL,
            S("Extensions add functions to the browser. They are programs of other people, so you "
              "see what each one may do before it is added."));
    Element* b = add(main, T_div, "buttons");
    text(act_link(b, "btn", "extensions", "add", S("file"), S("")), S("Add From File\xE2\x80\xA6"));
    text(act_link(b, "btn alt", "extensions", "add", S("folder"), S("")),
         S("Add a Folder\xE2\x80\xA6"));
    say(main, T_p, "dim sub",
        S("Extensions made for Chrome work here: files that end in .crx or .zip, or a folder with "
          "the files in it. Get them from the people who make them, for example from the releases "
          "of their project. A .crx file that you download can be opened from the list of "
          "downloads."));
    say(main, T_p, "dim sub",
        S("The browser never contacts the Chrome Web Store and never updates an extension by "
          "itself. To update one, add the newer file: it takes the place of the old one and keeps "
          "its settings."));
}

/**
 * Build about:extensions.
 * @param p (Profile*)
 * @param q (const Query*)
 * @param act (bool) it comes from a link of ours
 * @param o (Doc*)
 * @return (void)
 */
void page_extensions(Profile* p, const Query* q, bool act, Doc* o) {
    const char* why = NULL;
    Str v;
    char now[16];
    o->more  = rules;
    o->nmore = ARRAY_LEN(rules);
    if (!act && (v = query_get(q, "file")).n) {
        page_draft(v, o);
        return;
    }
    if (!act && query_get(q, "asks").n && page_asks(o))
        return;
    if (!act && query_get(q, "app").n && page_app(o))
        return;
    if (act) {
        const Ext* e = ext_find(query_get(q, "remove"));
        if (e) {
            page_remove(e, o);
            return;
        }
        snprintf(now, sizeof now, "%u", ext_ask_number());
        soon.file   = str_eq(query_get(q, "add"), S("file"));
        soon.folder = str_eq(query_get(q, "add"), S("folder"));
        if ((v = query_get(q, "allow")).n && str_eq(v, str_c(now)))
            ext_answer(true);
        const NativeApp* prog;
        u32 number;
        const bool said_no = str_eq(query_get(q, "no"), S("app"));
        v                  = query_get(q, "app");
        if (native_asking(&prog, &number) && (said_no || v.n)) {
            if (said_no || (u32)atoi(v.p) == number)
                native_answer(!said_no);
            if (page_app(o))
                return;
        }
        if (str_eq(query_get(q, "no"), S("allow")))
            ext_answer(false);
        else if (str_eq(query_get(q, "no"), S("install")))
            ext_page_end();
        if ((v = query_get(q, "install")).n)
            run_install(v, &why);
        run_deed(q);
    }
    page_list(o, why);
}
