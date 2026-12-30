#include "pages_priv.h"

/**
 * Append a link that acts on the lists and comes back to them.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param key (const char*)
 * @param value (Str)
 * @param label (const char*)
 * @param about (const char*) what a screen reader says in addition; or NULL
 * @return (void)
 */
static void list_link(Element* parent, const char* cls, const char* key, Str value,
                      const char* label, const char* about) {
    Element* e = act_link(parent, cls, "settings", key, value, S(""));
    text(e, str_c(label));
    stay_at(e, "lists");
    if (!about)
        return;
    Buf name = {0};
    buf_printf(&name, "%s, %s", tr(about), tr(label));
    el_set(e, ATOM("aria-label"), buf_str(&name));
    buf_free(&name);
}

/**
 * Append the switch of a row: On and Off, the one that holds as text and the other as a link.
 * @param row (Element*)
 * @param on (bool)
 * @param keys (const char* const[2]) what the link does: off, on
 * @param value (Str)
 * @param about (const char*)
 * @return (void)
 */
static void on_off(Element* row, bool on, const char* const keys[2], Str value, const char* about) {
    Element* seg = setting_choices(row, about);
    for (int is = 1; is >= 0; is--) {
        if (on == (is != 0))
            say(seg, T_b, NULL, is ? S("On") : S("Off"));
        else
            list_link(seg, "act", keys[is], value, is ? "On" : "Off", NULL);
        one_of(seg, on == (is != 0));
    }
}

/**
 * Write what is known about a filter list: how many rules, and since when.
 * @param l (const FilterList*) or NULL
 * @param out (Buf*)
 * @return (void)
 */
static void list_facts(const FilterList* l, Buf* out) {
    if (!l || l->too_big || !l->rules) {
        buf_puts(out, !l           ? tr_text(S("Not fetched yet"))
                      : l->too_big ? tr_text(S("Too large to be used"))
                                   : tr_text(S("No rules found in this file")));
        return;
    }
    put_count(out, l->rules);
    buf_puts(out, l->rules == 1 ? tr_text(S(" rule")) : tr_text(S(" rules")));
    buf_puts(out, S(" \xC2\xB7 "));
    put_updated(out, l->when);
}

/**
 * Append a row about a list.
 * @param o (Doc*)
 * @param title (Str)
 * @param l (const FilterList*) or NULL when it is not there
 * @param off (bool) say nothing of its rules
 * @return (Element*) the row
 */
static Element* list_row(Doc* o, Str title, const FilterList* l, bool off) {
    Element *row = add(o->main, T_div, "filter"), *what = say(row, T_span, "what", title);
    Buf facts = {0};
    list_facts(l, &facts);
    if (!off)
        say(what, T_span, "sub", buf_str(&facts));
    buf_free(&facts);
    return row;
}

/**
 * Find a list in the folder.
 * @param all (const FilterList*)
 * @param n (int)
 * @param file (const char*)
 * @return (const FilterList*) or NULL
 */
static const FilterList* list_find(const FilterList* all, int n, const char* file) {
    for (int i = 0; i < n; i++)
        if (!strcmp(all[i].file, file))
            return &all[i];
    return NULL;
}

/**
 * Append the lists that a user asks for one by one: cookie notices, and those of regions.
 * @param o (Doc*)
 * @param all (const FilterList*)
 * @param n (int)
 * @return (void)
 */
static void offers(Doc* o, const FilterList* all, int n) {
    static const char* const cookies[] = {"cookiesoff", "cookieson"};
    static const char* const regions[] = {"regionoff", "regionon"};
    const ListSource* s;
    bool on = false;
    for (int i = 0; (s = lists_source(i)); i++)
        on |= s->group == LIST_COOKIES && lists_wanted(s);
    Element *row  = add(o->main, T_div, "filter"),
            *what = say(row, T_span, "what", S("Cookie notices"));
    say(what, T_span, "sub",
        S("Hides them or answers no, never yes. At some sites a notice stays."));
    on_off(row, on, cookies, S("1"), "Cookie notices");
    say(o->main, T_h2, NULL, S("Ads in other languages"));
    for (int i = 0; (s = lists_source(i)); i++) {
        if (s->group != LIST_REGION)
            continue;
        on  = lists_wanted(s);
        row = list_row(o, str_c(s->what), list_find(all, n, s->file), !on);
        on_off(row, on, regions, str_c(s->file), s->what);
    }
}

/**
 * Append the button that fetches the lists now and the one that shows their folder, with what went
 * wrong the last time.
 * @param o (Doc*)
 * @param any (bool) there is a list
 * @return (void)
 */
static void list_tools(Doc* o, bool any) {
    bool busy;
    Str trouble    = lists_state(&busy);
    Element* tools = add(o->main, T_div, "update");
    if (busy)
        say(tools, T_span, "wait", S("Updating\xE2\x80\xA6"));
    else
        list_link(tools, any ? "btn alt" : "btn", "lists", S("update"),
                  any ? "Update Now" : "Fetch the Lists Once", NULL);
    list_link(tools, "btn alt", "lists", S("show"), "Show Folder", NULL);
    if (trouble.n && !busy)
        say(tools, T_span, "bad", trouble);
}

/**
 * Append a small print paragraph.
 * @param o (Doc*)
 * @param text (Str)
 * @return (void)
 */
static void note(Doc* o, Str text) { say(o->main, T_p, "dim sub", text); }

/**
 * Append the filter lists to the settings.
 * @param o (Doc*)
 * @return (void)
 */
void lists_settings(Doc* o) {
    static const char* const switches[] = {"listoff", "liston"};
    static const char* const agree[]    = {"listsoff", "listson"};
    const bool fresh                    = app_home()->prof.set.lists_fresh;
    int n;
    const FilterList* l = lists_all(&n);
    const bool any      = n > (list_find(l, n, OWN_RULES) != NULL);
    el_set(say(o->main, T_h2, NULL, S("Filter lists")), A_id, S("lists"));
    Element *row  = add(o->main, T_div, "filter"),
            *what = say(row, T_span, "what", S("Fetch filter lists and keep them up to date"));
    say(what, T_span, "sub",
        S("EasyList, EasyPrivacy and uBlock\xE2\x80\x99s, about 5 MB every few days"));
    on_off(row, fresh, agree, S("1"), "Fetch filter lists and keep them up to date");
    for (int i = 0; i < n; i++) {
        const ListSource* s = lists_source_of(str_c(l[i].file));
        if ((s && s->group != LIST_BASE) || !strcmp(l[i].file, OWN_RULES))
            continue;
        row = list_row(o, str_c(l[i].title), &l[i], false);
        if (!l[i].too_big)
            on_off(row, l[i].on, switches, str_c(l[i].file), l[i].title);
    }
    row = add(o->main, T_div, "filter");
    say(say(row, T_span, "what", S("Built-in list")), T_span, "sub",
        S("The best-known hosts of ads and trackers"));
    say(row, T_span, "sub", S("Always on"));
    if (fresh || any)
        offers(o, l, n);
    list_tools(o, any);
    note(o,
         S("The lists come from easylist.to and ublockorigin.github.io, those in other languages "
           "from filters.adtidy.org and easylist-downloads.adblockplus.org: only when this is on, "
           "or when you press the button. As with any download, those servers see your IP address, "
           "but not which sites you visit; every address is looked up on this device. Other lists "
           "in "
           "the same format work too: put them in the folder as .txt files. Pages that are open "
           "follow when you reload them."));
    note(o,
         S("By itself, the browser asks for each list at most once a day; pressing the button asks "
           "at once. No cookies are sent."));
}

/**
 * Do what was pressed among the filter lists.
 * @param q (const Query*)
 * @return (void)
 */
void lists_action(const Query* q) {
    Str v;
    if ((v = query_get(q, "listson")).n || query_get(q, "listsoff").n)
        lists_agree(v.n > 0);
    if ((v = query_get(q, "cookieson")).n || query_get(q, "cookiesoff").n)
        lists_want(LIST_COOKIES, S(""), v.n > 0);
    if ((v = query_get(q, "regionon")).n)
        lists_want(LIST_REGION, v, true);
    if ((v = query_get(q, "regionoff")).n)
        lists_want(LIST_REGION, v, false);
    if ((v = query_get(q, "liston")).n)
        lists_switch(v, true);
    if ((v = query_get(q, "listoff")).n)
        lists_switch(v, false);
    if (str_eq(query_get(q, "lists"), S("update")))
        lists_update();
    else if (str_eq(query_get(q, "lists"), S("show")))
        lists_reveal();
}
