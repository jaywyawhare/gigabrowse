#include "pages_priv.h"
#include "translate.h"
#include <stdio.h>
#include <stdlib.h>

#define PART "translation"

enum { DEFAULT, OWN };

static bool typing;
static bool bad;
static char typed[256];

/**
 * Do what the address of the settings page asks for about translation.
 * @param p (Profile*)
 * @param q (const Query*)
 * @return (void)
 */
void translate_action(Profile* p, const Query* q) {
    Str v = query_get(q, "translate"), url = str_trim(query_get(q, "translateurl"));
    typing = v.n && atoi(v.p) == OWN;
    bad    = false;
    if (url.n) {
        const bool ok = url.n < sizeof p->set.translate_url && translate_url_ok(url);
        snprintf(typed, sizeof typed, STR_FMT, STR_ARG(url));
        bad = typing = !ok;
        if (ok)
            snprintf(p->set.translate_url, sizeof p->set.translate_url, STR_FMT, STR_ARG(url));
    } else if (v.n && atoi(v.p) == DEFAULT)
        p->set.translate_url[0] = 0;
    if (query_get(q, "translateforget").n)
        p->set.translate_agreed[0] = 0;
}

/**
 * Append the field for the address of a server of one's own.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
static void put_field(Profile* p, Doc* o) {
    Element* f = add(o->main, T_form, NULL);
    el_set(f, A_action, S("about:settings"));
    act_form(f);
    Element* in = add(f, T_input, NULL);
    el_set(in, A_name, S("translateurl"));
    el_set(in, ATOM("aria-label"), tr_text(S("Address of the translation server")));
    el_set(in, A_placeholder, S("https://translate.example"));
    el_set(in, A_autocomplete, S("off"));
    el_set(in, ATOM("spellcheck"), S("false"));
    el_set(in, A_value, str_c(bad ? typed : p->set.translate_url));
    say(o->main, T_p, "sub",
        bad ? S("This address cannot be used: it has to begin with https://, or with http:// for a "
                "server on this computer. Nothing was changed.")
            : S("Write the address of a LibreTranslate compatible server, and press Return."));
}

/**
 * Build the part of the settings about translating pages.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
void translate_settings(Profile* p, Doc* o) {
    const bool own = p->set.translate_url[0] != 0;
    el_set(say(o->main, T_h2, NULL, S("Translation")), A_id, S(PART));
    Element* s = setting(o, "Translate pages with");
    choice_at(s, PART, "translate", DEFAULT, !own && !typing, translate_company);
    choice_at(s, PART, "translate", OWN, own || typing, "My own server");
    if (own || typing)
        put_field(p, o);
    say(o->main, T_p, "sub",
        S("Nothing is sent before you choose Translate Page. Then the text on the screen goes to "
          "this service, without form fields, passwords and frames."));
    if (!own)
        say(o->main, T_p, "sub",
            S("MyMemory keeps what it is sent for a long time and may pass it on to its partners. "
              "Do not translate anything confidential."));
    if (p->set.translate_agreed[0]) {
        s = setting(o, "Ask again before sending text");
        choice_at(s, PART, "translateforget", 1, false, "Ask Again");
    }
    typing = bad = false;
}
