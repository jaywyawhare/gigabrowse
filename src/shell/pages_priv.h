#ifndef SHELL_PAGES_PRIV_H
#define SHELL_PAGES_PRIV_H
#include "shell.h"
#include "cssc.h"

#define LD(light, dark) LIGHT_DARK(RGB(light), COMMA, RGB(dark))
#define GREY LD(0x6e6e73, 0x9d9da3)
#define HAIR PX(1), KW(solid), LD(0xececef, 0x313135)
#define ELLIPSIS D(overflow, KW(hidden)), D(text_overflow, KW(ellipsis)), D(white_space, KW(nowrap))

typedef struct Doc {
    Page* page;
    Document* d;
    Element* main;
    const CRule* more;
    int nmore;
    const CKeyframe* frames;
    int nframes;
} Doc;

/**
 * Append a new element to parent and return it; cls may be NULL.
 * @param parent (Element*)
 * @param tag (Atom)
 * @param cls (const char*)
 * @return (Element*)
 */
static inline Element* add(Element* parent, Atom tag, const char* cls) {
    Element* e = el_new(parent->n.doc, NS_HTML, tag);
    if (cls)
        el_set(e, A_class, str_c(cls));
    node_append(&parent->n, &e->n);
    return e;
}

/**
 * Append a text node unless s is empty.
 * @param parent (Element*)
 * @param s (Str)
 * @return (void)
 */
static inline void text(Element* parent, Str s) {
    if (s.n)
        node_append(&parent->n, text_new(parent->n.doc, tr_text(s)));
}

/**
 * Append a new element that holds text and return it.
 * @param parent (Element*)
 * @param tag (Atom)
 * @param cls (const char*)
 * @param s (Str)
 * @return (Element*)
 */
static inline Element* say(Element* parent, Atom tag, const char* cls, Str s) {
    Element* e = add(parent, tag, cls);
    text(e, s);
    return e;
}

/**
 * Append a link and return it.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param url (Str)
 * @param s (Str)
 * @return (Element*)
 */
static inline Element* link_to(Element* parent, const char* cls, Str url, Str s) {
    Element* e = say(parent, T_a, cls, s);
    el_set(e, A_href, url);
    return e;
}

Element* page_head(Doc* o, Str title);
Str short_host(Str url);
Element* setting(Doc* o, const char* title);
void choice(Element* seg, const char* key, int v, bool on, const char* label);
Element* setting_choices(Element* row, const char* title);
void one_of(Element* seg, bool on);
void glyph(Element* parent, Icon ic, int size);
void image(Element* parent, const char* cls, Str src);
void surface_url(const Surface* s, Buf* out);
void icon_url(Profile* prof, Str url, Buf* out);
void put_count(Buf* b, size_t n);

typedef struct Query {
    char *t, *k[8], *v[8];
    int n;
} Query;

Str query_get(const Query* q, const char* k);
Element* act_link(Element* parent, const char* cls, const char* page, const char* key, Str value,
                  Str keep);
Str page_nonce(void);
void act_form(Element* form);
void settings_action(Profile* p, const Query* q);
Element* setting(Doc* o, const char* title);
void choice(Element* seg, const char* key, int v, bool on, const char* label);
void stay_at(Element* link, const char* id);
void choice_at(Element* seg, const char* part, const char* key, int v, bool on, const char* label);
void fact(Element* table, const char* k, Str v);
void put_updated(Buf* b, f64 when);
void keys_rows(Doc* o, const Map* m, const char* title, const char* id, const char* key);

typedef struct LiveEvent {
    Page* page;
    Element* target;
    Element* button;
    Str type, act;
    Str key;
    bool alt, meta, ctrl;
    f32 y;
} LiveEvent;

typedef struct Library {
    Page* page;
    Element *tools, *search, *found, *list, *toast;
    Words words;
    bool by_keys;
} Library;

void library_build(Doc* o, Str title, const char* hint, Str query, Library* out);
void library_free(Library* l);
bool library_of(Page* p, Library* out);
bool library_searching(const Library* l);
void library_listen(Page* p, LibraryKind kind);
bool library_event(const LiveEvent* ev);
void library_empty(Library* l);
void library_say(Library* l, bool undo, const char* before, Str title, const char* after);
void library_quiet(Library* l);
Element* library_undo(Page* p);
void library_search(Library* l, Str query);
bool library_wants_rows(const Library* l);
int library_rows(const Library* l);
int library_focused_row(Library* l);
void library_focus_row(Library* l, int n);
void library_refill(Library* l, void (*fill)(Library*));
bool history_event(const LiveEvent* ev);
bool bookmarks_event(const LiveEvent* ev);
bool downloads_event(const LiveEvent* ev);
bool passwords_event(const LiveEvent* ev);
bool autofill_event(const LiveEvent* ev);
bool passkeys_event(const LiveEvent* ev);
bool searches_event(const LiveEvent* ev);
void history_refresh(Page* p);
void bookmarks_refresh(Page* p);
void downloads_refresh(Page* p);
void passwords_refresh(Page* p);
void passkeys_refresh(Page* p);
void searches_refresh(Page* p);
bool shortcuts_event(const LiveEvent* ev);
void shortcuts_refresh(Page* p);
void autofill_refresh(Page* p);
bool archive_event(const LiveEvent* ev);
void archive_refresh(Page* p);
bool sync_event(const LiveEvent* ev);
void sync_refresh(Page* p);
bool phone_event(const LiveEvent* ev);
void phone_refresh(Page* p);
Element* page_main(Page* p);
bool signins_event(const LiveEvent* ev);
void signins_refresh(Page* p);

typedef struct IconCache {
    Map hosts;
} IconCache;

void icon_cache_free(IconCache* c);
void put_icon(Profile* p, Element* row, Str url, IconCache* c);
void say_marked(Element* parent, const Words* w, Str s);
void put_address(Element* parent, const Words* w, Str url);
Element* put_button(Element* parent, const char* cls, const char* act, const char* label);
Element* library_field(Element* form, Atom tag, const char* cls, const char* label, Str value);
Element* put_cross(Element* parent, const char* act, const char* label);
Element* row_of(Element* e);
Element* part_of(Element* e, const char* cls);
void set_data(Element* e, const char* name, const char* fmt, ...) PRINTF_LIKE(3, 4);
Str get_data(const Element* e, const char* name);
f64 num_data(const Element* e, const char* name);
Element* listed_row(Element* list, const char* cls);
Element* day_block(Element* list, f64 when, const char* remove);
void day_bounds(f64 when, f64* from, f64* to);
void clock_text(f64 when, char out[16]);

void page_history(Profile* p, Str query, Doc* o);
void page_bookmarks(Profile* p, Str query, Doc* o);
void page_downloads(Profile* p, Str query, Doc* o);
void page_kept(const Query* q, Doc* o);
void kept_settings(Profile* p, Doc* o);
void kept_action(Profile* p, const Query* q);
void page_permissions(Profile* p, const Query* q, bool act, Doc* o);
void page_passwords(Str query, Doc* o);
void page_passkeys(Str query, Doc* o);
void page_searches(Str query, Doc* o);
void page_shortcuts(Str query, Doc* o);
void page_archive(Str query, Doc* o);
void page_sync(Doc* o);
void page_form_look(Doc* o);
void page_form_again(Page* p, void (*into)(Element*), bool typing);
Element* page_row(Element* m, Str title, Str sub);
void page_phone(Doc* o);
void page_signins(const Query* q, bool act, Doc* o);
extern const char* const tidy_names[];
void closed_settings(Profile* p, Doc* o);
void closed_action(Profile* p, const Query* q);
bool shelf_build(Str name, const Query* q, bool act, Doc* o);
void page_new_tab(Profile* p, Doc* o);
void private_points(Element* m);
void start_action(Profile* p, const Query* q, const Page* pg);
void settings_stale(const Page* but);
void page_links(Profile* p, const Query* q, bool act, Doc* o);
void page_live(const Query* q, bool act, Doc* o);
void page_welcome(Profile* p, const Query* q, bool act, Doc* o);
void page_space(const Query* q, bool act, Doc* o);
void page_locked(bool act, Doc* o);
void page_extensions(Profile* p, const Query* q, bool act, Doc* o);
void danger_settings(Profile* p, Doc* o);
void danger_action(Profile* p, const Query* q);
void encrypted_setting(Profile* p, Doc* o);
void dns_settings(Profile* p, Doc* o);
void proxy_settings(Profile* p, Doc* o);
void proxy_action(Profile* p, const Query* q);
void dns_action(Profile* p, const Query* q);
void downloads_settings(Profile* p, Doc* o);
void downloads_action(Profile* p, const Query* q);
void translate_settings(Profile* p, Doc* o);
void translate_action(Profile* p, const Query* q);
bool about_build(Profile* p, Str name, const Query* q, bool act, Doc* o);
void about_settings(Profile* p, Doc* o);
void about_action(Profile* p, const Query* q);
void about_style(Doc* o);
void about_links(Element* m);
void lists_settings(Doc* o);
void lists_action(const Query* q);
void power_setting(Profile* p, Doc* o);
void power_action(Profile* p, const Query* q);
void rules_style(Doc* o);
void rules_settings(Doc* o);
void rules_action(const Query* q);
#endif
