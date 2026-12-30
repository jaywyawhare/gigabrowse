#include "pages_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGE "links"

static const CRule look[] = {
    R(SEL(CLASS("rule")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(align_items, KW(center)),
      D(gap, PX(8)), D(margin, PX(14), PX(0), PX(0)), D(font_size, PX(13))),
    R(SEL(CLASS("rule"), CHILD, TAG(input)), D(width, KW(auto)), D(flex, NUM(1), NUM(1), PX(200)),
      D(height, PX(32)), D(min_width, PX(0))),
    R(SEL(TAG(select)), D(font, KW(inherit)), D(height, PX(32)), D(max_width, PX(210)),
      D(padding, PX(0), PX(8)), D(border, PX(1), KW(solid), LD(0xcfcfd6, 0x4a4a50)),
      D(border_radius, PX(8)), D(background_color, LD(0xffffff, 0x252528)), D(color, KW(inherit))),
    R(SEL(TAG(button)), D(font, KW(inherit)), D(border, PX(0), KW(none)), D(height, PX(32))),
    R(SEL(CLASS("does")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(14)),
      D(font_size, PX(13)), D(white_space, KW(nowrap))),
    R(SEL(CLASS("goes")), D(font_weight, NUM(500)), D(margin_inline_end, PX(8))),
    R(SEL(CLASS("filter"), CLASS("on")), D(background_color, LD(0xf2f6ff, 0x24303f)),
      D(margin, PX(0), PX(-10)), D(padding, PX(14), PX(10)), D(border_radius, PX(8))),
    R(SEL(CLASS("none")), D(color, LD(0xc3c3c8, 0x4d4d52))),
    R(SEL(CLASS("bad")), D(color, LD(0xb3261e, 0xff8a80))),
    R(SEL(CLASS("answer")), D(margin, PX(12), PX(0), PX(0))),
    R(SEL(CLASS("key")), D(max_width, PX(150)))};

typedef struct Said {
    const char* bad;
    int edit;
    bool changed, key;
} Said;

/**
 * Read where a link is to open: "window", "quick", "tab" or "space" and its number.
 * @param v (Str)
 * @param r (LinkRule*)
 * @return (bool)
 */
static bool read_place(Str v, LinkRule* r) {
    static const char* const words[] = {"window", "quick", "space", "tab"};
    for (int i = 0; i < LINK__N; i++)
        if (str_eq(v, str_c(words[i])) || (i == LINK_SPACE && str_starts(v, S("space ")))) {
            r->place = (u8)i;
            r->space = i == LINK_SPACE ? CLAMP(atoi(v.p + 6), 0, space_count() - 1) : 0;
            return true;
        }
    return false;
}

/**
 * Make the rule that the form describes, a new one or in the place of another.
 * @param q (const Query*)
 * @param out (Said*)
 * @return (void)
 */
static void take_rule(const Query* q, Said* out) {
    Str typed = query_get(q, "what"), from = query_get(q, "from"), at = query_get(q, "at");
    ptrdiff_t sp = str_find_ch(from, ' ');
    char *who    = str_dupz(str_sub(from, 0, sp < 0 ? 0 : (size_t)sp)),
         *name   = str_dupz(sp < 0 ? S("") : str_sub(from, (size_t)sp + 1, from.n));
    Buf what     = {0};
    LinkRule r   = {NULL, who, name, 0, 0};
    int i        = at.n ? atoi(at.p) : -1;
    bool any     = !str_trim(typed).n;
    if (any && !*who)
        out->bad = "Write a site, or choose a program.";
    else if (!any && !link_pattern(typed, &what))
        out->bad = "This is not a site or a part of an address.";
    else if (!read_place(query_get(q, "to"), &r))
        out->bad = "Choose where the link is to open.";
    buf_putc(&what, 0);
    r.what = what.p;
    if (!out->bad && !link_rule_put(i, &r))
        out->bad = "There is no room for more rules.";
    out->changed = !out->bad;
    out->edit    = out->bad ? i : -1;
    buf_free(&what);
    free(who);
    free(name);
}

/**
 * Do what the address of the page asks for.
 * @param p (Profile*)
 * @param q (const Query*)
 * @param out (Said*)
 * @return (void)
 */
static void act_on(Profile* p, const Query* q, Said* out) {
    Str v;
    if ((v = query_get(q, "to")).p)
        take_rule(q, out);
    else if ((v = query_get(q, "edit")).n)
        out->edit = CLAMP(atoi(v.p), -1, (int)p->set.rules.n - 1);
    else if ((v = query_get(q, "remove")).n)
        link_rule_remove(atoi(v.p));
    else if ((v = query_get(q, "up")).n)
        link_rule_move(atoi(v.p), -1);
    else if ((v = query_get(q, "down")).n)
        link_rule_move(atoi(v.p), 1);
    else if (query_get(q, "undo").n)
        link_undo();
    else if ((v = query_get(q, "all")).n) {
        p->set.links = str_eq(v, S("quick")) ? LINK_QUICK : LINK_WINDOW;
        profile_save_settings(p);
    } else if ((v = query_get(q, "key")).p) {
        out->key = true;
        out->bad = quick_key_set(str_trim(v));
    } else if (query_get(q, "default").n)
        plat_default_browser_ask();
    out->changed |= query_get(q, "remove").n > 0;
}

/**
 * Append a setting with a line about it, and return its row.
 * @param o (Doc*)
 * @param name (const char*)
 * @param about (const char*)
 * @return (Element*)
 */
static Element* put_set(Doc* o, const char* name, const char* about) {
    Element* r = add(o->main, T_div, "set");
    say(say(r, T_span, "what", str_c(name)), T_span, "sub", str_c(about));
    return r;
}

/**
 * Append a choice: bold when it is on, else a link that makes it.
 * @param seg (Element*)
 * @param key (const char*)
 * @param value (Str)
 * @param on (bool)
 * @param label (Str)
 * @return (void)
 */
static void put_choice(Element* seg, const char* key, Str value, bool on, Str label) {
    if (on)
        say(seg, T_b, NULL, label);
    else
        text(act_link(seg, "act", PAGE, key, value, S("")), label);
    one_of(seg, on);
}

/**
 * Begin a form that comes back to this page.
 * @param parent (Element*)
 * @return (Element*)
 */
static Element* put_form(Element* parent) {
    Element *f = add(parent, T_form, "rule"), *t = add(f, T_input, NULL);
    el_set(f, A_action, S("about:" PAGE));
    el_set(t, A_type, S("hidden"));
    el_set(t, A_name, S("t"));
    el_set(t, A_value, page_nonce());
    return f;
}

/**
 * Append a field for text.
 * @param form (Element*)
 * @param name (const char*)
 * @param label (const char*)
 * @param hint (const char*)
 * @param value (Str)
 * @return (Element*)
 */
static Element* put_input(Element* form, const char* name, const char* label, const char* hint,
                          Str value) {
    Element* in = add(form, T_input, NULL);
    el_set(in, A_type, S("text"));
    el_set(in, A_name, str_c(name));
    el_set(in, ATOM("aria-label"), tr_text(str_c(label)));
    el_set(in, A_placeholder, tr_text(str_c(hint)));
    el_set(in, A_autocomplete, S("off"));
    el_set(in, ATOM("spellcheck"), S("false"));
    el_set(in, A_value, value);
    return in;
}

/**
 * Append a menu.
 * @param form (Element*)
 * @param name (const char*)
 * @param label (const char*)
 * @return (Element*)
 */
static Element* put_select(Element* form, const char* name, const char* label) {
    Element* s = add(form, T_select, NULL);
    el_set(s, A_name, str_c(name));
    el_set(s, ATOM("aria-label"), tr_text(str_c(label)));
    return s;
}

/**
 * Append an item of a menu.
 * @param select (Element*)
 * @param value (Str)
 * @param on (bool)
 * @param label (Str)
 * @return (void)
 */
static void put_option(Element* select, Str value, bool on, Str label) {
    Element* e = say(select, T_option, NULL, label);
    el_set(e, A_value, value);
    if (on)
        el_set(e, A_selected, S(""));
}

typedef struct Programs {
    Element* select;
    Str chosen;
    bool found;
    Map seen;
} Programs;

/**
 * Append a program to the menu of programs, once.
 * @param ud (void*) Programs*
 * @param id (Str)
 * @param name (Str)
 * @return (void)
 */
static void put_program(void* ud, Str id, Str name) {
    Programs* v = ud;
    if (!id.n || map_has(&v->seen, id))
        return;
    map_set(&v->seen, id, (void*)1);
    bool on = str_eq(id, v->chosen);
    Buf b = {0}, says = {0};
    buf_printf(&b, STR_FMT " " STR_FMT, STR_ARG(id), STR_ARG(name));
    buf_printf(&says, tr("From " STR_FMT), STR_ARG(name.n ? name : id));
    put_option(v->select, buf_str(&b), on, buf_str(&says));
    v->found |= on;
    buf_free(&b);
    buf_free(&says);
}

/**
 * Append the menu of programs: those that run now and those that rules are about.
 * @param form (Element*)
 * @param chosen (Str) the identifier
 * @return (void)
 */
static void put_programs(Element* form, Str chosen) {
    const LinkRules* l = &app.prof.set.rules;
    Programs v = {put_select(form, "from", "The program it comes from"), chosen, false, {0}};
    put_option(v.select, S(""), false, S("From any program"));
    for (size_t i = 0; i < l->n; i++)
        put_program(&v, str_c(l->p[i].from), str_c(l->p[i].program));
    plat_programs(put_program, &v);
    if (chosen.n && !v.found)
        put_program(&v, chosen, S(""));
    map_free(&v.seen);
}

/**
 * Append the menu of places in which links can open.
 * @param form (Element*)
 * @param r (const LinkRule*) what is chosen
 * @return (void)
 */
static void put_places(Element* form, const LinkRule* r) {
    static const u8 order[]          = {LINK_SPACE, LINK_QUICK, LINK_TAB, LINK_WINDOW};
    static const char* const words[] = {"space", "quick", "tab", "window"};
    Element* s                       = put_select(form, "to", "Where it opens");
    int spaces                       = space_count() > 1 ? space_count() : 0;
    u8 place                         = r->place == LINK_SPACE && !spaces ? LINK_WINDOW : r->place;
    for (size_t i = 0; i < ARRAY_LEN(order); i++)
        for (int k = 0; k < (order[i] == LINK_SPACE ? spaces : 1); k++) {
            Buf value = {0}, label = {0};
            buf_puts(&value, str_c(words[i]));
            if (order[i] == LINK_SPACE)
                buf_printf(&value, " %d", k);
            link_goal_text(order[i], k, &label);
            put_option(s, buf_str(&value),
                       place == order[i] && (place != LINK_SPACE || r->space == k),
                       buf_str(&label));
            buf_free(&value);
            buf_free(&label);
        }
}

/**
 * Append a button that sends a form.
 * @param form (Element*)
 * @param cls (const char*)
 * @param label (const char*)
 * @return (void)
 */
static void put_send(Element* form, const char* cls, const char* label) {
    el_set(say(form, T_button, cls, str_c(label)), A_type, S("submit"));
}

/**
 * Append an action of a rule, with a name that tells it from those of the others.
 * @param parent (Element*)
 * @param key (const char*)
 * @param i (int)
 * @param label (const char*)
 * @param name (const char*) what it is called by a screen reader
 * @param what (Str) the rule
 * @param off (bool) it cannot be done
 * @return (void)
 */
static void put_act(Element* parent, const char* key, int i, const char* label, const char* name,
                    Str what, bool off) {
    if (off) {
        el_set(say(parent, T_span, "none", str_c(label)), ATOM("aria-hidden"), S("true"));
        return;
    }
    char n[12];
    snprintf(n, sizeof n, "%d", i);
    Element* a = act_link(parent, "act", PAGE, key, str_c(n), S(""));
    text(a, str_c(label));
    Buf b = {0};
    buf_printf(&b, "%s " STR_FMT, tr(name), STR_ARG(what));
    el_set(a, ATOM("aria-label"), buf_str(&b));
    el_set(a, A_title, tr_text(str_c(name)));
    buf_free(&b);
}

/**
 * Append the row of a rule.
 * @param o (Doc*)
 * @param i (int)
 * @param on (bool) it is the one that was asked about
 * @return (void)
 */
static void put_rule(Doc* o, int i, bool on) {
    const LinkRules* l = &app.prof.set.rules;
    const LinkRule* r  = &l->p[i];
    Buf what = {0}, goes = {0}, from = {0};
    link_pattern_text(str_c(r->what), &what);
    link_goal_text(r->place, r->space, &goes);
    Element *row = add(o->main, T_div, on ? "filter on" : "filter"),
            *at  = say(row, T_span, "what", buf_str(&what));
    if (*r->from) {
        buf_printf(&from, tr("From %s"), *r->program ? r->program : r->from);
        say(at, T_span, "sub", buf_str(&from));
    }
    Element* does = add(row, T_div, "does");
    say(does, T_span, "goes", buf_str(&goes));
    if (l->n > 1) {
        put_act(does, "up", i, "\xE2\x86\x91", "Move up", buf_str(&what), i == 0);
        put_act(does, "down", i, "\xE2\x86\x93", "Move down", buf_str(&what), i + 1 == (int)l->n);
    }
    put_act(does, "edit", i, "Change", "Change", buf_str(&what), false);
    put_act(does, "remove", i, "Remove", "Remove", buf_str(&what), false);
    buf_free(&what);
    buf_free(&goes);
    buf_free(&from);
}

/**
 * Append the form in which a rule is made or changed.
 * @param o (Doc*)
 * @param q (const Query*) what was typed when it was refused
 * @param s (const Said*)
 * @return (void)
 */
static void put_editor(Doc* o, const Query* q, const Said* s) {
    const LinkRule none = {"", "", "", space_count() > 1 ? LINK_SPACE : LINK_QUICK, 0};
    const LinkRule* r   = s->edit >= 0 ? &app.prof.set.rules.p[s->edit] : &none;
    Buf what            = {0};
    bool refused        = s->bad && !s->key;
    if (refused)
        buf_puts(&what, query_get(q, "what"));
    else if (str_starts(str_c(r->what), S("*")))
        link_part_text(str_c(r->what), &what);
    else if (*r->what)
        link_pattern_text(str_c(r->what), &what);
    Element* f = put_form(o->main);
    put_input(f, "what", "Site, address or a part of one", "github.com, or a part of an address",
              buf_str(&what));
    put_programs(f, str_c(r->from));
    put_places(f, r);
    if (s->edit >= 0) {
        Element* at = add(f, T_input, NULL);
        char n[12];
        snprintf(n, sizeof n, "%d", s->edit);
        el_set(at, A_type, S("hidden"));
        el_set(at, A_name, S("at"));
        el_set(at, A_value, str_c(n));
    }
    put_send(f, "btn", s->edit >= 0 ? "Save" : "Add Rule");
    if (refused)
        el_set(say(o->main, T_p, "bad answer", str_c(s->bad)), A_role, S("alert"));
    buf_free(&what);
}

/**
 * Append the field that tells where a link would go, with the answer.
 * @param o (Doc*)
 * @param url (Str) what was asked, or empty
 * @param from (Str) identifier and name of a program, or empty
 * @param to (const LinkGoal*) the answer; NULL: this cannot come from another program
 * @return (void)
 */
static void put_test(Doc* o, Str url, Str from, const LinkGoal* to) {
    ptrdiff_t sp = str_find_ch(from, ' ');
    say(o->main, T_h2, NULL, S("Where would this link go?"));
    Element* f = put_form(o->main);
    put_input(f, "try", "A link", "https://example.org/page", url);
    put_programs(f, str_sub(from, 0, sp < 0 ? 0 : (size_t)sp));
    put_send(f, "btn alt", "Test");
    if (!url.n)
        return;
    Element* p = add(o->main, T_p, "answer");
    el_set(p, A_role, S("status"));
    if (!to) {
        text(p, S("Nowhere: other programs can only open web addresses and files."));
        return;
    }
    Buf b = {0};
    link_goal_text(to->place, to->space, &b);
    say(p, T_b, NULL, buf_str(&b));
    b.n = 0;
    if (to->rule < 0)
        buf_puts(&b, app.prof.set.rules.n ? tr_text(S(", as no rule fits it"))
                                          : tr_text(S(", as there are no rules")));
    else
        buf_printf(&b, tr(", by rule %d"), to->rule + 1);
    if (to->place == LINK_TAB)
        buf_puts(&b, tr_text(S(". Without such a tab, a new one in the last window")));
    text(p, buf_str(&b));
    buf_free(&b);
}

/**
 * Append the choice of the key for the quick window.
 * @param o (Doc*)
 * @param s (const Said*)
 * @return (void)
 */
static void put_key(Doc* o, const Said* s) {
    static const char* const keys[] = {"alt+space", "ctrl+alt+space", "alt+shift+space"};
    const char* now                 = app.prof.set.quick_key;
    const char* title               = "Key for the quick window";
    Element* set =
        put_set(o, title,
                "Works in every program and needs no permission: the system tells this browser "
                "about this one key and no other.");
    Element* seg = setting_choices(set, title);
    put_choice(seg, "key", S(""), !*now, S("Off"));
    bool known = !*now;
    for (size_t i = 0; i <= ARRAY_LEN(keys); i++) {
        const char* key = i < ARRAY_LEN(keys) ? keys[i] : now;
        if (i == ARRAY_LEN(keys) && known)
            continue;
        Buf b = {0};
        quick_key_text(key, &b);
        put_choice(seg, "key", str_c(key), !strcmp(key, now), buf_str(&b));
        known |= !strcmp(key, now);
        buf_free(&b);
    }
    Element* f = put_form(o->main);
    say(f, T_span, "dim", S("Another key"));
    el_set(put_input(f, "key", "Another key", "control option b", S("")), A_class, S("key"));
    put_send(f, "btn alt", "Use");
    if (s->key && s->bad)
        el_set(say(f, T_span, "bad", str_c(s->bad)), A_role, S("alert"));
}

/**
 * Append whether macOS sends links here, with a button that has it ask the user about that.
 * @param o (Doc*)
 * @return (void)
 */
static void put_default(Doc* o) {
    int is = plat_default_browser();
    if (is < 0)
        return;
    Element* r = put_set(o, "Default browser",
                         is ? "Links in other programs open in this browser."
                            : "Links in other programs open in another browser. This one does not "
                              "ask you to change that.");
    if (!is)
        text(act_link(r, "btn alt", PAGE, "default", S("1"), S("")), S("Make Default\xE2\x80\xA6"));
}

/**
 * Read an address that was typed to be tested, which may lack its beginning.
 * @param typed (Str)
 * @param out (Buf*)
 * @return (bool) false when no other program can open it
 */
static bool read_test(Str typed, Buf* out) {
    typed       = str_trim(typed);
    ptrdiff_t c = str_find_ch(typed, ':');
    bool bare   = typed.n && (c < 0 || ((size_t)c + 1 < typed.n && ch_digit(typed.p[c + 1])));
    Buf full    = {0};
    if (bare)
        buf_puts(&full, S("https://"));
    buf_puts(&full, typed);
    bool ok = link_allowed(buf_str(&full), out);
    buf_free(&full);
    return ok;
}

/**
 * Build about:links, first doing what its address asks for.
 * @param p (Profile*)
 * @param q (const Query*)
 * @param act (bool) it is from a page of ours
 * @param o (Doc*)
 * @return (void)
 */
void page_links(Profile* p, const Query* q, bool act, Doc* o) {
    Said s  = {.edit = -1};
    Str url = query_get(q, "try"), from = query_get(q, "from");
    Buf clean = {0};
    if (act) {
        act_on(p, q, &s);
        links_shown();
    }
    bool good   = read_test(url, &clean);
    LinkGoal to = {.rule = -1};
    if (good)
        to = link_goal(buf_str(&clean), str_sub(from, 0, (size_t)MAX(0, str_find_ch(from, ' '))));
    buf_free(&clean);
    o->more  = look;
    o->nmore = ARRAY_LEN(look);
    page_head(o, S("Links From Other Programs"));
    say(o->main, T_h1, NULL, S("Links From Other Programs"));
    say(o->main, T_p, "dim",
        S("What happens when you click a link in Mail, Messages or any other "
          "program."));
    Element* seg = setting_choices(
        put_set(o, "Links open in", "Unless one of the rules below fits."), "Links open in");
    put_choice(seg, "all", S("window"), p->set.links != LINK_QUICK, S("Last Window"));
    put_choice(seg, "all", S("quick"), p->set.links == LINK_QUICK, S("Quick Window"));
    put_key(o, &s);
    put_default(o);
    say(o->main, T_h2, NULL, S("Rules"));
    for (int i = 0; i < (int)p->set.rules.n; i++)
        put_rule(o, i, i == to.rule || i == s.edit);
    put_editor(o, q, &s);
    if (s.changed)
        text(act_link(say(o->main, T_p, "answer", S("The rules have changed. ")), "act", PAGE,
                      "undo", S("1"), S("")),
             S("Undo"));
    say(o->main, T_p, "dim answer",
        p->set.rules.n > 1
            ? S("The first rule that fits a link counts. A site includes everything below it.")
            : S("A site includes everything below it: github.com also means gist.github.com."));
    put_test(o, url, from, good ? &to : NULL);
}
