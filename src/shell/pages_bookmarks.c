#include "keep_find.h"
#include "keep_side.h"
#include "keep_ui.h"
#include "marks.h"
#include "pages_priv.h"
#include "os.h"
#include <math.h>
#include <stdio.h>
#define ROWS 60
#define INDENT 22

typedef struct Removed {
    MarkList marks;
    int at;
} Removed;

static VEC(Removed) removed;

static const char* const places[] = {"row", "row before", "row after", "row into"};

typedef enum { PLACE_NONE, PLACE_BEFORE, PLACE_AFTER, PLACE_INTO, PLACE__N } Place;

/**
 * Append what says how much is in a folder.
 * @param p (const Profile*)
 * @param t (Element*)
 * @param i (int)
 * @return (void)
 */
static void put_contents(const Profile* p, Element* t, int i) {
    Buf b = {0};
    int dirs, marks = marks_inside(p, i, &dirs);
    if (marks || !dirs)
        buf_printf(&b, marks ? trn((u64)marks, "%d bookmark", "%d bookmarks") : tr("Empty"), marks);
    if (dirs) {
        buf_puts(&b, marks ? S(", ") : S(""));
        buf_printf(&b, trn((u64)dirs, "%d folder", "%d folders"), dirs);
    }
    say(t, T_span, "u", buf_str(&b));
    buf_free(&b);
}

/**
 * Append the name of a folder with the button that opens and closes it.
 * @param p (const Profile*)
 * @param r (Element*)
 * @param i (int)
 * @return (void)
 */
static void put_folder(const Profile* p, Element* r, int i) {
    const Bookmark* m = &p->marks.p[i];
    set_data(r, "data-path", "folder %d", i);
    el_set(r, ATOM("data-title"), str_c(m->title));
    Element* g = add(r, T_span, m->shut ? "dir" : "dir on");
    glyph(g, IC_DOWN, 10);
    glyph(g, IC_FOLDER, 16);
    Element* t    = add(r, T_div, "t");
    Element* name = put_button(t, "name", "fold", "");
    text(name, str_c(m->title));
    el_set(name, ATOM("aria-expanded"), m->shut ? S("false") : S("true"));
    put_contents(p, t, i);
}

/**
 * Append what is known about a page besides its name: the passage that was found, the note, and
 * how many highlights and which copy there are.
 * @param l (Library*)
 * @param t (Element*)
 * @param x (const Keep*) or NULL
 * @param passage (Str) empty: none
 * @return (void)
 */
static void put_known(Library* l, Element* t, const Keep* x, Str passage) {
    Buf b = {0};
    if (passage.n)
        say_marked(add(t, T_div, "passage"), &l->words, passage);
    if (!x)
        return;
    if (*x->note)
        say_marked(add(t, T_div, "own"), &l->words, str_c(x->note));
    if (x->highs.n)
        buf_printf(&b, trn(x->highs.n, "%zu highlight", "%zu highlights"), x->highs.n);
    if (x->copied || b.n) {
        Buf to       = {0};
        Element* row = add(t, T_div, "extra");
        keep_copy_url(x, &to);
        if (b.n)
            link_to(row, "more", buf_str(&to), buf_str(&b));
        if (x->copied)
            link_to(row, "more", buf_str(&to), S("Kept Copy"));
        buf_free(&to);
    }
    buf_free(&b);
}

/**
 * Append the small picture of a page, if there is one.
 * @param r (Element*)
 * @param x (const Keep*) or NULL
 * @return (void)
 */
static void put_picture(Element* r, const Keep* x) {
    KeepCopy c;
    if (!x || !x->copied || !keep_copy_read(keeps_all(), x, &c))
        return;
    if (c.picture.n) {
        Buf url = {0};
        buf_puts(&url, S("data:image/jpeg;base64,"));
        base64_put(c.picture, &url);
        image(r, "shot", buf_str(&url));
        buf_free(&url);
    }
    keep_copy_free(&c);
}

/**
 * Append the name and address of a bookmark, and while searching the folder it is in.
 * @param p (Profile*)
 * @param l (Library*)
 * @param r (Element*)
 * @param i (int)
 * @param passage (Str)
 * @param icons (IconCache*)
 * @return (void)
 */
static void put_link(Profile* p, Library* l, Element* r, int i, Str passage, IconCache* icons) {
    Str url = str_c(p->marks.p[i].url), title = str_trim(str_c(p->marks.p[i].title));
    bool named = title.n && !str_eq(title, url);
    put_icon(p, r, url, icons);
    Element *t = add(r, T_div, "t"), *a = link_to(t, named ? "name" : "name bare", url, S(""));
    if (named)
        say_marked(a, &l->words, title);
    else
        put_address(a, &l->words, url);
    if (named)
        put_address(add(t, T_span, "u"), &l->words, url);
    int up = library_searching(l) ? marks_up(p, i) : -1;
    if (up >= 0)
        text(add(t, T_span, "where"), str_c(p->marks.p[up].title));
    const Keep* x = keeps_find(keeps_all(), url);
    put_known(l, t, x, passage);
    put_picture(r, x);
}

/**
 * Append a row for bookmark or folder i.
 * @param p (Profile*)
 * @param l (Library*)
 * @param i (int)
 * @param passage (Str)
 * @param icons (IconCache*)
 * @return (void)
 */
static void put_mark(Profile* p, Library* l, int i, Str passage, IconCache* icons) {
    const Bookmark* m = &p->marks.p[i];
    const bool folder = mark_is_folder(m), tree = !library_searching(l);
    Element* r = listed_row(l->list, "row");
    set_data(r, "data-i", "%d", i);
    if (tree && m->level)
        set_data(r, "style", "margin-inline-start:%dpx", MIN(m->level, 10) * INDENT - 10);
    if (tree) {
        Element* g = say(r, T_span, "grip", S("\xE2\x89\xA1"));
        el_set(g, ATOM("aria-hidden"), S("true"));
    }
    if (folder)
        put_folder(p, r, i);
    else
        put_link(p, l, r, i, passage, icons);
    static const char small[] = "flat quiet";
    Element* does             = add(r, T_div, "does");
    const Keep* x             = folder ? NULL : keeps_find(keeps_all(), str_c(m->url));
    if (x && x->when > 0)
        put_button(does, small, "read", keep_unread(x) ? "Mark as Read" : "Mark as Unread");
    put_button(does, small, "edit", folder ? "Rename" : "Edit");
    put_cross(does, "del", folder ? "Remove folder and what is in it" : "Remove bookmark");
}

/**
 * Append the next rows of what a search has found, the best first.
 * @param p (Profile*)
 * @param l (Library*)
 * @param rows (int)
 * @return (void)
 */
static void put_found(Profile* p, Library* l, int rows) {
    IconCache icons = {0};
    KeepHits hits   = {0};
    const Str typed = control_value(l->search);
    const size_t at = (size_t)num_data(l->list, "data-next");
    size_t i        = at;
    KeepQuery q;
    keep_query_parse(&q, typed);
    keeps_search(typed, SIZE_MAX, 0, &hits);
    for (; i < hits.n && rows > 0; i++) {
        KeepHit* h = &hits.p[i];
        if (!keep_passage(&q, h))
            continue;
        put_mark(p, l, h->mark, str_c(h->passage ? h->passage : ""), &icons);
        rows--;
    }
    set_data(l->list, "data-next", "%d", i < hits.n ? (int)i : (int)p->marks.n);
    keep_query_free(&q);
    keep_hits_free(&hits);
    icon_cache_free(&icons);
}

/**
 * Append the next rows, up to a number of them.
 * @param p (Profile*)
 * @param l (Library*)
 * @param rows (int)
 * @return (void)
 */
static void put_rows(Profile* p, Library* l, int rows) {
    IconCache icons = {0};
    int i           = (int)num_data(l->list, "data-next");
    if (library_searching(l)) {
        put_found(p, l, rows);
        return;
    }
    while (i < (int)p->marks.n && rows > 0) {
        const Bookmark* m = &p->marks.p[i];
        if (!keep_hides(str_c(m->url))) {
            put_mark(p, l, i, S(""), &icons);
            rows--;
        }
        i = m->shut ? marks_end(p, i) : i + 1;
    }
    icon_cache_free(&icons);
    set_data(l->list, "data-next", "%d", i);
    if (i > 1 && i == (int)p->marks.n)
        say(l->list, T_p, "dim after sub",
            os_brand.meta_keys
                ? S("Drag a bookmark by its lines to move it, also into a folder. Or press "
                    "\xE2\x8C\xA5\xE2\x86\x91 and \xE2\x8C\xA5\xE2\x86\x93 on it, "
                    "\xE2\x8C\xA5\xE2\x86\x92 for the folder above it and "
                    "\xE2\x8C\xA5\xE2\x86\x90 to leave one.")
                : S("Drag a bookmark by its lines to move it, also into a folder. Or press Alt+Up "
                    "and Alt+Down on it, Alt+Right for the folder above it and Alt+Left to leave "
                    "one."));
}

/**
 * Make all rows anew.
 * @param p (Profile*)
 * @param l (Library*)
 * @param rows (int)
 * @return (void)
 */
static void fill(Profile* p, Library* l, int rows) {
    library_empty(l);
    side_fill(l);
    set_data(l->list, "data-next", "%d", 0);
    set_data(l->list, "data-gen", "%u", p->marks_gen + keeps_all()->gen);
    put_rows(p, l, rows);
    if (l->list->n.first)
        return;
    char hint[200];
    snprintf(hint, sizeof hint, tr("Press %s on a page to keep it."),
             os_brand.meta_keys ? "Command-D" : command_keys(CMD_BOOKMARK));
    say(l->list, T_p, "dim after", library_searching(l) ? S("No bookmark matches.") : str_c(hint));
}

/**
 * Make as many rows anew as there are.
 * @param l (Library*)
 * @return (void)
 */
static void refill(Library* l) { fill(&app.prof, l, MAX(ROWS, library_rows(l))); }

/**
 * Build about:bookmarks.
 * @param p (Profile*)
 * @param query (Str)
 * @param o (Doc*)
 * @return (void)
 */
void page_bookmarks(Profile* p, Str query, Doc* o) {
    Library l;
    library_build(o, S("Bookmarks"), "Search bookmarks", query, &l);
    put_button(l.tools, "flat", "folder", "New Folder");
    Element* to = put_button(l.tools, "flat", "export", "Export\xE2\x80\xA6");
    el_set(to, A_title, tr_text(S("Write a file that other browsers read")));
    Element* from = link_to(l.tools, "flat", S("about:import"), S("Import\xE2\x80\xA6"));
    el_set(from, ATOM("aria-label"), tr_text(S("Import from another browser")));
    el_set(from, A_title, tr_text(S("Import from another browser")));
    side_make(&l);
    fill(p, &l, ROWS);
    library_free(&l);
    library_listen(o->page, LIB_BOOKMARKS);
}

/**
 * Return the index of the bookmark that a row was made for, or -1 when it is gone.
 * @param row (Element*)
 * @return (int)
 */
static int index_of(Element* row) {
    const Profile* p = &app.prof;
    int i            = (int)num_data(row, "data-i");
    Element* a       = part_of(row, "name");
    Str url = a ? el_get(a, A_href) : get_data(row, "data-url"), name = get_data(row, "data-title");
    const bool there = i >= 0 && (size_t)i < p->marks.n;
    if (there && str_eq(url.n ? url : S(""), str_c(p->marks.p[i].url)) &&
        (!name.n || str_eq(name, str_c(p->marks.p[i].title))))
        return i;
    if (url.n)
        return profile_mark_find(p, url);
    for (size_t k = 0; k < p->marks.n && name.n; k++)
        if (mark_is_folder(&p->marks.p[k]) && str_eq(name, str_c(p->marks.p[k].title)))
            return (int)k;
    return -1;
}

/**
 * Return the row of bookmark i, or NULL.
 * @param l (Library*)
 * @param i (int)
 * @return (Element*)
 */
static Element* row_at(Library* l, int i) {
    for (Element* r = el_first_child(&l->list->n); r; r = el_next_sibling(r))
        if (row_of(r) == r && (int)num_data(r, "data-i") == i)
            return r;
    return NULL;
}

/**
 * Tell the menu and the other pages that the bookmarks have changed.
 * @return (void)
 */
static void changed(void) {
    plat_marks_changed();
    pages_touch(LIB_BOOKMARKS);
}

/**
 * Show what has moved where it is now, with the folders open that it went into.
 * @param l (Library*)
 * @param i (int) where it is
 * @param focus (bool)
 * @return (void)
 */
static void moved_to(Library* l, int i, bool focus) {
    bool opened = false;
    for (int up = marks_up(&app.prof, i); up >= 0; up = marks_up(&app.prof, up)) {
        opened |= app.prof.marks.p[up].shut;
        app.prof.marks.p[up].shut = false;
    }
    if (opened)
        profile_save_marks(&app.prof);
    changed();
    const int focused = library_focused_row(l);
    refill(l);
    Element* row = focus ? row_at(l, i) : NULL;
    if (row)
        page_set_focus(l->page, part_of(row, "name"), true);
    else if (focus)
        library_focus_row(l, focused);
}

/**
 * Forget what Undo would bring back.
 * @return (void)
 */
static void drop_removed(void) {
    for (size_t i = 0; i < removed.n; i++)
        marks_free(&removed.p[i].marks);
    removed.n = 0;
}

/**
 * Remove a bookmark or a folder with what is in it, which Undo can bring back.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void remove_mark(Library* l, Element* row) {
    int i = index_of(row);
    if (i < 0)
        return;
    if (!library_undo(l->page))
        drop_removed();
    Removed r   = {.at = i};
    int focused = library_focused_row(l);
    marks_take(&app.prof, i, &r.marks);
    vec_push(&removed, r);
    changed();
    refill(l);
    size_t n = 0;
    for (size_t k = 0; k < removed.n; k++)
        n += removed.p[k].marks.n;
    char many[80]     = "";
    const Bookmark* m = &r.marks.p[0];
    const bool one    = removed.n == 1;
    if (!one)
        snprintf(many, sizeof many, tr("%zu bookmarks"), n);
    else if (n > 1)
        snprintf(many, sizeof many, tr(" with %zu in it"), n - 1);
    library_say(l, true, "Removed ", one ? str_c(*m->title ? m->title : m->url) : S(""), many);
    library_focus_row(l, focused);
}

/**
 * Append a field for editing with its label.
 * @param form (Element*)
 * @param id (const char*)
 * @param label (const char*)
 * @param value (Str)
 * @return (Element*)
 */
static Element* put_field(Element* form, const char* id, const char* label, Str value) {
    Element* in = add(form, T_input, id);
    el_set(in, A_type, S("text"));
    el_set(in, ATOM("aria-label"), tr_text(str_c(label)));
    el_set(in, A_placeholder, tr_text(str_c(label)));
    el_set(in, A_autocomplete, S("off"));
    el_set(in, ATOM("spellcheck"), S("false"));
    el_set(in, A_value, value);
    return in;
}

/**
 * Put fields for the title and the address, or the name of a folder, in the place of a row's
 * contents.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void edit_mark(Library* l, Element* row) {
    int i = index_of(row);
    refill(l);
    row = i < 0 ? NULL : row_at(l, i);
    if (!row)
        return;
    const Bookmark* m = &app.prof.marks.p[i];
    const bool folder = mark_is_folder(m);
    if (!folder)
        el_set(row, ATOM("data-url"), str_c(m->url));
    while (row->n.first)
        node_remove(row->n.first);
    Element* f    = add(row, T_form, "edit");
    Element* name = put_field(f, "title", folder ? "Name" : "Title", str_c(m->title));
    if (!folder) {
        const Keep* x = keeps_find(keeps_all(), str_c(m->url));
        put_field(f, "address", "Address", str_c(m->url));
        put_field(f, "remark", "Note", str_c(x ? x->note : ""));
    }
    Element* bar = add(f, T_div, "bar");
    Element* ok  = put_button(bar, "btn", "save", "Save");
    el_set(ok, A_type, S("submit"));
    put_button(bar, "btn alt", "cancel", "Cancel");
    el_set(add(bar, T_span, "bad"), A_role, S("alert"));
    page_set_focus(l->page, name, false);
    control_set_range(name, 0, UINT32_MAX, 0);
}

/**
 * End editing a row; focus its link again.
 * @param l (Library*)
 * @param i (int)
 * @return (void)
 */
static void end_edit(Library* l, int i) {
    refill(l);
    Element* row = row_at(l, i);
    page_set_focus(l->page, row ? part_of(row, "name") : l->search, false);
}

/**
 * Take over the note of a row, and what is kept with the page when its address was changed.
 * @param row (Element*)
 * @param was (Str) the address before
 * @param now (Str)
 * @return (void)
 */
static void take_note(Element* row, Str was, Str now) {
    Element* in    = part_of(row, "remark");
    const Str note = in ? str_cut(str_trim(control_value(in)), KEEP_NOTE_MOST) : S("");
    Keeps* k       = keeps_all();
    if (!str_eq(was, now) && profile_mark_find(&app.prof, was) < 0)
        keeps_move(k, was, now);
    Keep* x = keeps_find(k, now);
    if (!in || str_eq(note, str_c(x ? x->note : "")))
        return;
    x = x ? x : keeps_get(k, now);
    set_z(&x->note, note);
    keeps_put(k, x);
}

/**
 * Take over what was entered in a row.
 * @param row (Element*)
 * @return (bool) false when it is no address
 */
static bool take_edit(Element* row) {
    int i = index_of(row);
    if (i < 0)
        return true;
    Bookmark* m = &app.prof.marks.p[i];
    Element* at = part_of(row, "address");
    Str entered = at ? control_value(at) : S("");
    Buf url     = {0};
    if (str_eq(entered, str_c(m->url)))
        buf_puts(&url, entered);
    else if (omni_classify(entered, 0, &url) != OMNI_URL) {
        buf_free(&url);
        return false;
    }
    Str title = str_trim(control_value(part_of(row, "title")));
    if (!title.n)
        title = mark_is_folder(m) ? str_c(m->title) : buf_str(&url);
    char *u = str_dupz(buf_str(&url)), *t = str_dupz(title), *was = m->url;
    buf_free(&url);
    free(m->title);
    m->url   = u;
    m->title = t;
    if (at)
        take_note(row, str_c(was), str_c(u));
    free(was);
    if (at)
        el_set(row, ATOM("data-url"), str_c(u));
    else
        el_set(row, ATOM("data-title"), str_c(t));
    profile_save_marks(&app.prof);
    changed();
    return true;
}

/**
 * Take over what was entered and end editing, or say what is wrong.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void save_edit(Library* l, Element* row) {
    if (take_edit(row)) {
        end_edit(l, index_of(row));
        return;
    }
    node_set_text_content(&part_of(row, "bad")->n, S("This is not an address."));
    page_set_focus(l->page, part_of(row, "address"), false);
}

/**
 * Before something else is done with the list: keep what was entered in the row being edited, as
 * far as it makes sense.
 * @param l (Library*)
 * @return (void)
 */
static void keep_edit(Library* l) {
    Element* form = part_of(l->list, "edit");
    if (form)
        take_edit(row_of(form));
}

/**
 * Bring back the bookmarks that were removed last.
 * @param l (Library*)
 * @return (void)
 */
static void undo(Library* l) {
    for (size_t i = removed.n; i-- > 0;)
        marks_restore(&app.prof, &removed.p[i].marks, removed.p[i].at);
    drop_removed();
    changed();
    library_quiet(l);
    refill(l);
}

/**
 * Open or close a folder.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void fold(Library* l, Element* row) {
    int i = index_of(row);
    if (i < 0 || !mark_is_folder(&app.prof.marks.p[i]))
        return;
    app.prof.marks.p[i].shut ^= true;
    profile_save_marks(&app.prof);
    pages_touch(LIB_BOOKMARKS);
    refill(l);
    row = row_at(l, i);
    if (row)
        page_set_focus(l->page, part_of(row, "name"), true);
}

/**
 * Make a folder, before the row that has the keyboard or at the top, and have it named.
 * @param l (Library*)
 * @return (void)
 */
static void new_folder(Library* l) {
    if (library_searching(l))
        library_search(l, S(""));
    int i = marks_folder_new(&app.prof, S("New Folder"), 0, 0);
    changed();
    refill(l);
    page_scroll_to(l->page, 0, 0, false);
    Element* row = row_at(l, i);
    if (row)
        edit_mark(l, row);
}

/**
 * Mark a page as read, or as still to be read.
 * @param l (Library*)
 * @param row (Element*)
 * @return (void)
 */
static void turn_read(Library* l, Element* row) {
    const int i = index_of(row);
    Keep* x     = i < 0 ? NULL : keeps_find(keeps_all(), str_c(app.prof.marks.p[i].url));
    if (!x)
        return;
    const int focused = library_focused_row(l);
    x->read           = keep_unread(x) ? floor(wall_ms()) : 0;
    keeps_put(keeps_all(), x);
    refill(l);
    library_focus_row(l, focused);
}

/**
 * Do what a button of the page says.
 * @param l (Library*)
 * @param act (Str)
 * @param row (Element*) around the button, or NULL
 * @param button (Element*)
 * @return (void)
 */
static void act_on(Library* l, Str act, Element* row, Element* button) {
    if (!row || !part_of(row, "edit"))
        keep_edit(l);
    if (side_act(l, act, button)) {
        fill(&app.prof, l, ROWS);
        page_scroll_to(l->page, 0, 0, false);
        return;
    }
    if (str_eq(act, S("undo")))
        undo(l);
    else if (str_eq(act, S("folder")))
        new_folder(l);
    else if (str_eq(act, S("export"))) {
        if (app_front())
            keeps_save_as(app_front(), control_value(l->search));
    } else if (!row)
        return;
    else if (str_eq(act, S("fold")))
        fold(l, row);
    else if (str_eq(act, S("read")))
        turn_read(l, row);
    else if (str_eq(act, S("del")))
        remove_mark(l, row);
    else if (str_eq(act, S("edit")))
        edit_mark(l, row);
    else if (str_eq(act, S("save")))
        save_edit(l, row);
    else if (str_eq(act, S("cancel")))
        end_edit(l, index_of(row));
}

/**
 * Say where the dragged row would go at a height of the page: before or after a row, or into a
 * folder.
 * @param l (Library*)
 * @param held (Element*)
 * @param y (f32) from the top of the page
 * @param how (Place*)
 * @return (Element*) the row, or NULL
 */
static Element* place_at(Library* l, Element* held, f32 y, Place* how) {
    Element* last = NULL;
    *how          = PLACE_NONE;
    for (Element* r = el_first_child(&l->list->n); r; r = el_next_sibling(r)) {
        Box* b = row_of(r) == r ? box_of(&r->n) : NULL;
        if (!b)
            continue;
        Rect q = box_page_rect(b, false);
        last   = r;
        if (y >= q.y + q.h)
            continue;
        const f32 part = q.h > 0 ? (y - q.y) / q.h : 0;
        *how           = part < .5f ? PLACE_BEFORE : PLACE_AFTER;
        if (el_has(r, ATOM("data-title")) && part >= .25f && part < .75f)
            *how = PLACE_INTO;
        break;
    }
    if (last && *how == PLACE_NONE)
        *how = PLACE_AFTER;
    const int i = last ? index_of(last) : -1, from = index_of(held);
    if (i < 0 || from < 0 || (i >= from && i < marks_end(&app.prof, from)))
        *how = PLACE_NONE;
    return *how == PLACE_NONE ? NULL : last;
}

/**
 * Take the mark of the place a dragged row would go to from the rows.
 * @param l (Library*)
 * @return (void)
 */
static void unmark_place(Library* l) {
    for (int k = PLACE_BEFORE; k < PLACE__N; k++) {
        Element* r = part_of(l->list, places[k] + 4);
        if (r)
            el_set(r, A_class, S("row"));
    }
}

/**
 * Show where the row that is held would go, and scroll when the pointer is at an end of the page.
 * @param l (Library*)
 * @param held (Element*)
 * @param y (f32) from the top of the page
 * @return (void)
 */
static void drag_row(Library* l, Element* held, f32 y) {
    enum { EDGE_H = 48, STEP = 14 };

    Place how;
    unmark_place(l);
    Element* to = place_at(l, held, y, &how);
    if (to)
        el_set(to, A_class, str_c(places[how]));
    f32 x, top, w, h, dpr;
    page_scroll_pos(l->page, &x, &top);
    page_viewport(l->page, &w, &h, &dpr);
    if (y < top + 3 * EDGE_H && top > 0)
        page_scroll_to(l->page, x, top - STEP, false);
    else if (y > top + h - EDGE_H)
        page_scroll_to(l->page, x, top + STEP, false);
}

/**
 * Put the row that was held where it was let go.
 * @param l (Library*)
 * @param held (Element*)
 * @param y (f32) from the top of the page
 * @return (void)
 */
static void drop_row(Library* l, Element* held, f32 y) {
    Profile* p = &app.prof;
    Place how;
    Element* row = place_at(l, held, y, &how);
    int to = row ? index_of(row) : -1, from = index_of(held), now = from;
    const int n = (int)p->marks.n;
    if (to < 0 || from < 0) {
        refill(l);
        return;
    }
    const Bookmark* m = &p->marks.p[to];
    Box* b            = box_of(&row->n);
    Rect q            = b ? box_page_rect(b, false) : (Rect){0};
    bool went;
    if (how == PLACE_INTO)
        went = marks_put(p, from, to, &now);
    else if (how == PLACE_BEFORE)
        went = marks_move(p, from, to, m->level, &now);
    else if (y >= q.y + q.h)
        went = marks_move(p, from, n, 0, &now);
    else if (mark_is_folder(m) && !m->shut && marks_end(p, to) > to + 1)
        went = marks_move(p, from, to + 1, m->level + 1, &now);
    else
        went = marks_move(p, from, marks_end(p, to), m->level, &now);
    if (went)
        moved_to(l, now, false);
    else
        refill(l);
}

/**
 * Follow the pointer from the grip of a row until it is let go.
 * @param ev (const LiveEvent*)
 * @param l (Library*)
 * @return (bool)
 */
static bool drag(const LiveEvent* ev, Library* l) {
    Element* held = part_of(l->list, "held");
    if (str_eq(ev->type, S("pointerdown"))) {
        Element* row = row_of(ev->target);
        if (!row || !el_has_class(ev->target, ATOM("grip")) || index_of(row) < 0)
            return false;
        keep_edit(l);
        el_set(row, A_class, S("row held"));
        page_set_pointer_capture(l->page, ev->target);
        return true;
    }
    if (!held)
        return false;
    if (str_eq(ev->type, S("pointermove")))
        drag_row(l, held, ev->y);
    else if (str_eq(ev->type, S("pointerup")))
        drop_row(l, held, ev->y);
    else
        refill(l);
    return true;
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
        end_edit(l, index_of(row));
        return true;
    }
    if (str_eq(ev->key, S("Backspace")) || str_eq(ev->key, S("Delete"))) {
        remove_mark(l, row);
        return true;
    }
    int by = str_eq(ev->key, S("ArrowUp")) ? -1 : str_eq(ev->key, S("ArrowDown")) ? 1 : 0;
    int in = str_eq(ev->key, S("ArrowLeft")) ? -1 : str_eq(ev->key, S("ArrowRight")) ? 1 : 0;
    int i  = index_of(row), now;
    if ((!by && !in) || library_searching(l) || i < 0 || ev->meta || ev->ctrl)
        return false;
    if (!ev->alt) {
        const Bookmark* m = &app.prof.marks.p[i];
        if (!in || !mark_is_folder(m))
            return false;
        if (m->shut == (in > 0))
            fold(l, row);
        return true;
    }
    if (by ? marks_step(&app.prof, i, by, &now) : marks_shift(&app.prof, i, in, &now))
        moved_to(l, now, true);
    return true;
}

/**
 * Handle an event in about:bookmarks.
 * @param ev (const LiveEvent*)
 * @return (bool) true: the page has dealt with it
 */
bool bookmarks_event(const LiveEvent* ev) {
    if (library_event(ev))
        return true;
    Library l;
    bool done = false;
    if (!library_of(ev->page, &l))
        return false;
    if (part_of(l.list, "held") && str_eq(ev->key, S("Escape")))
        done = drag(ev, &l);
    else if (str_eq(ev->type, S("click")) && ev->act.n) {
        act_on(&l, ev->act, row_of(ev->button), ev->button);
        done = true;
    } else if (str_eq(ev->type, S("input")) && ev->target == l.search) {
        keep_edit(&l);
        fill(&app.prof, &l, ROWS);
        page_scroll_to(l.page, 0, 0, false);
    } else if (str_eq(ev->type, S("scroll")) &&
               num_data(l.list, "data-next") < (f64)app.prof.marks.n) {
        if (library_wants_rows(&l))
            put_rows(&app.prof, &l, ROWS);
    } else if (str_starts(ev->type, S("pointer")))
        done = drag(ev, &l);
    else if (str_eq(ev->type, S("keydown")) && row_of(ev->target))
        done = key(ev, &l, row_of(ev->target));
    library_free(&l);
    return done;
}

/**
 * Show bookmarks that were changed elsewhere, unless one is being edited or dragged here.
 * @param p (Page*)
 * @return (void)
 */
void bookmarks_refresh(Page* p) {
    Library l;
    if (library_of(p, &l) &&
        num_data(l.list, "data-gen") != app.prof.marks_gen + keeps_all()->gen &&
        !part_of(l.list, "edit") && !part_of(l.list, "held"))
        library_refill(&l, refill);
    library_free(&l);
}
