#include "os.h"
#include "pages_priv.h"
#include "sync.h"
#include "window_priv.h"
#include <math.h>
#include <openssl/crypto.h>
#include <stdio.h>
#include <time.h>

#define OWN_FOLDER "GigaBrowse Sync"
#define QR_EDGE 4
#define QR_DOT 4

static const CRule look[] = {
    R(SEL(TAG(button)), D(font, KW(inherit)), D(border, NUM(0)), D(color, KW(inherit)),
      D(background_color, KW(transparent))),
    R(SEL(CLASS("btn")), D(font_size, PX(13)), D(padding, PX(5), PX(14)),
      D(background_color, RGB(0x0a6cff)), D(color, RGB(0xffffff))),
    R(SEL(CLASS("set"), DESC, CLASS("btn"), OR, CLASS("line"), DESC, CLASS("btn")),
      D(padding, PX(3), PX(12))),
    R(SEL(CLASS("btn"), CLASS("grave")), D(background_color, RGB(0xc62828))),
    R(SEL(CLASS("btn"), CLASS("grave"), IS_(hover)), D(background_color, RGB(0xa81f1f))),
    R(SEL(CLASS("seg"), CHILD, TAG(button)), D(font, KW(inherit)), D(font_weight, KW(inherit))),
    R(SEL(CLASS("seg"), CHILD, TAG(button), IS_(hover)),
      D(background_color, LD(0xdfdfe4, 0x36363a))),
    R(SEL(CLASS("seg"), CHILD, TAG(button), CLASS("on")),
      D(background_color, LD(0xffffff, 0x5a5a60)),
      D(box_shadow, PX(0), PX(1), PX(2), RGBA(0, 0, 0, .16))),
    R(SEL(CLASS("set"), CHILD, CLASS("what")), D(flex, NUM(1), NUM(1), PX(240))),
    R(SEL(CLASS("line")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(8)),
      D(align_items, KW(center))),
    R(SEL(TAG(textarea)), D(font, KW(inherit)), D(box_sizing, KW(border_box)), D(width, PCT(100)),
      D(height, PX(64)), D(padding, PX(8), PX(11)), D(margin, PX(8), PX(0), PX(10)),
      D(border, PX(1), KW(solid), LD(0xcfcfd6, 0x4a4a50)), D(border_radius, PX(8)),
      D(background_color, LD(0xffffff, 0x252528)), D(color, KW(inherit)), D(resize, KW(none))),
    R(SEL(CLASS("called")), D(width, PX(220))),
    R(SEL(CLASS("bad")), D(color, LD(0xb3261e, 0xff8a80)), D(font_size, PX(13))),
    R(SEL(CLASS("code")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(20), PX(28)),
      D(align_items, KW(center)), D(margin, PX(14), PX(0))),
    R(SEL(CLASS("qr")), D(display, KW(block)), D(border_radius, PX(8)),
      D(background_color, RGB(0xffffff)), D(image_rendering, IDENT("pixelated"))),
    R(SEL(CLASS("same")), D(font_family, KW(monospace)), D(font_size, PX(30)),
      D(font_weight, NUM(600)), D(letter_spacing, PX(3)), D(margin, PX(14), PX(0))),
    R(SEL(CLASS("words")), D(display, KW(grid)),
      D(grid_template_columns, PX(118), PX(118), PX(118)), D(gap, PX(8)), D(margin, PX(0)),
      D(padding, PX(0)), D(list_style, KW(none))),
    R(SEL(CLASS("words"), CHILD, ANY), D(padding, PX(5), PX(10)), D(border_radius, PX(7)),
      D(background_color, LD(0xf2f2f5, 0x2a2a2d)), D(font_weight, NUM(600))),
    R(SEL(CLASS("words"), DESC, CLASS("k")), D(font_weight, NUM(400)), D(font_size, PX(12)),
      D(margin_inline_end, PX(6))),
    R(SEL(TAG(button), IS_(focus_visible), OR, TAG(textarea), IS_(focus)),
      D(outline, PX(2), KW(solid), RGB(0x0a6cff)), D(outline_offset, PX(1))),
    M(CM_MAX_W(440), SEL(CLASS("words")), D(grid_template_columns, PX(118), PX(118))),
};

/**
 * Give a page the look of this one.
 * @param o (Doc*)
 * @return (void)
 */
void page_form_look(Doc* o) {
    o->more  = look;
    o->nmore = ARRAY_LEN(look);
}

static struct {
    const Page* page;
    char* folder;
    bool used;
    bool words;
    bool naming;
    bool leaving;
    u64 removing;
    const char* bad;
    char why[240];
} g_ui;

/**
 * Forget what the page was in the middle of.
 * @param page (const Page*) the one that is shown now
 * @return (void)
 */
static void begin_with(const Page* page) {
    free(g_ui.folder);
    memset(&g_ui, 0, sizeof g_ui);
    g_ui.page = page;
}

/**
 * Append a row with a title and a text below it.
 * @param m (Element*)
 * @param title (Str)
 * @param sub (Str)
 * @return (Element*) for what stands at its end
 */
Element* page_row(Element* m, Str title, Str sub) {
    Element *row = add(m, T_div, "set"), *what = say(row, T_span, "what", title);
    if (sub.n)
        say(what, T_span, "sub", sub);
    return add(row, T_div, "line");
}

/**
 * Append a choice between off and on.
 * @param m (Element*)
 * @param title (const char*)
 * @param sub (const char*)
 * @param act (const char*) of its buttons, which have what they set in data-on
 * @param on (bool)
 * @return (void)
 */
static void put_switch(Element* m, const char* title, const char* sub, const char* act, bool on) {
    static const char* const names[] = {"Off", "On"};
    Element* seg                     = add(page_row(m, str_c(title), str_c(sub)), T_div, "seg");
    for (int i = 0; i < 2; i++) {
        Element* b = put_button(seg, i == on ? "on" : NULL, act, names[i]);
        set_data(b, "data-on", "%d", i);
        el_set(b, ATOM("aria-pressed"), i == on ? S("true") : S("false"));
        Buf label = {0};
        buf_printf(&label, "%s: %s", tr(title), tr(names[i]));
        el_set(b, ATOM("aria-label"), buf_str(&label));
        buf_free(&label);
    }
}

/**
 * Append what went wrong, if something did.
 * @param m (Element*)
 * @return (void)
 */
static void put_bad(Element* m) {
    if (g_ui.bad)
        el_set(say(m, T_p, "bad", str_c(g_ui.bad)), A_role, S("alert"));
}

/**
 * Append the field for the words of a group.
 * @param m (Element*)
 * @param act (const char*) of the button
 * @return (void)
 */
static void put_words_field(Element* m, const char* act) {
    Element* in = add(m, T_textarea, "typed");
    el_set(in, ATOM("aria-label"), tr_text(S("The twelve words")));
    el_set(in, A_placeholder, tr_text(S("The twelve words, with a space between two")));
    el_set(in, A_autocomplete, S("off"));
    el_set(in, ATOM("spellcheck"), S("false"));
    put_bad(m);
    Element* b = add(m, T_div, "line");
    put_button(b, "btn", act, "Join");
    put_button(b, "btn alt", "drop", "Cancel");
}

/**
 * Append the path of a folder, with "~" for that of the user.
 * @param b (Buf*)
 * @param path (const char*)
 * @return (void)
 */
static void put_path(Buf* b, const char* path) {
    const Str h      = str_c(os_folder(OS_HOME));
    const bool below = h.n > 1 && str_starts(str_c(path), h) && path[h.n] == '/';
    buf_printf(b, "%s%s", below ? "~" : "", below ? path + h.n : path);
}

/**
 * Append what there is to do while nothing is set up.
 * @param m (Element*)
 * @return (void)
 */
static void put_begin(Element* m) {
    Buf b = {0}, path = {0};
    if (!g_ui.folder) {
        say(m, T_p, NULL,
            S("Choose a folder that your devices share: in iCloud Drive or another service that "
              "keeps folders the same, on a network, or on a USB stick. Files that nobody can read "
              "without your key are put there, and nothing goes anywhere else."));
        put_bad(m);
        put_button(add(m, T_div, "line"), "btn", "folder", "Choose Folder\xE2\x80\xA6");
        return;
    }
    put_path(&path, g_ui.folder);
    buf_putc(&path, 0);
    say(m, T_h2, NULL, g_ui.used ? S("Join your other devices") : S("Your first device"));
    if (g_ui.used) {
        buf_printf(
            &b,
            tr("Another device uses %s already. Enter the twelve words that it shows on this "
               "page under Add a Device. Your bookmarks here are kept and those from there are "
               "added; where a setting differs, the one from there counts."),
            path.p);
        say(m, T_p, NULL, buf_str(&b));
        put_words_field(m, "join");
    } else {
        buf_printf(&b,
                   tr("No device uses %s yet. This one makes a new key and writes the first files. "
                      "Then it shows twelve words for the next device."),
                   path.p);
        say(m, T_p, NULL, buf_str(&b));
        put_bad(m);
        Element* line = add(m, T_div, "line");
        put_button(line, "btn", "start", "Start Here");
        put_button(line, "btn alt", "drop", "Cancel");
    }
    buf_free(&path);
    buf_free(&b);
}

/**
 * Append how long ago something was.
 * @param b (Buf*)
 * @param when (f64) wall_ms
 * @return (void)
 */
static void put_ago(Buf* b, f64 when) {
    const f64 min = (wall_ms() - when) / 6e4;
    if (min < 2)
        buf_puts(b, tr_text(S("just now")));
    else if (min < 120)
        buf_printf(b, tr("%.0f minutes ago"), floor(min));
    else if (min < 48 * 60)
        buf_printf(b, tr("%.0f hours ago"), floor(min / 60));
    else
        buf_printf(b, tr("%.0f days ago"), floor(min / 1440));
}

/**
 * Append how it goes.
 * @param m (Element*)
 * @param s (const SyncStatus*)
 * @return (void)
 */
static void put_state(Element* m, const SyncStatus* s) {
    Buf b = {0}, path = {0};
    put_path(&path, s->folder);
    if (s->state == SYNC_NO_FOLDER)
        buf_puts(&b, tr_text(S("The folder is not there now. It goes on when it is back.")));
    else if (s->state == SYNC_NO_WRITE)
        buf_puts(&b,
                 tr_text(S("The folder cannot be written. Look whether it is full or protected.")));
    else if (!s->last)
        buf_puts(&b, tr_text(S("Working\xE2\x80\xA6")));
    else {
        buf_puts(&b, tr_text(S("In step ")));
        put_ago(&b, s->last);
        buf_puts(&b,
                 tr_text(S(". The folder is looked at every minute while the browser is open.")));
    }
    put_button(page_row(m, buf_str(&path), buf_str(&b)), "btn alt", "now", "Sync Now");
    put_switch(m, "History", "Pages of the last visits, with their titles.", "history", s->history);
    put_switch(m, "Passwords",
               s->waits ? "They wait until you unlock your passwords."
                        : "Exchanged only while your passwords are unlocked. Cards and passkeys "
                          "stay on each device.",
               "passwords", s->passwords);
    say(m, T_p, "sub",
        S("Bookmarks, spaces with their pinned tabs and folders, favorites and settings always go "
          "along. What is open, cookies and sign-ins do not."));
    buf_free(&path);
    buf_free(&b);
}

/**
 * Append the devices.
 * @param m (Element*)
 * @param s (const SyncStatus*)
 * @return (void)
 */
static void put_devices(Element* m, const SyncStatus* s) {
    say(m, T_h2, NULL, S("Devices"));
    for (size_t i = 0; i < s->n; i++) {
        const SyncDevice* d = &s->devices[i];
        const u64 id        = sync_id_short(&d->id);
        const bool asks     = !d->me && g_ui.removing == id;
        Buf b               = {0};
        if (d->me)
            buf_puts(&b, tr_text(S("This device")));
        else if (asks)
            buf_puts(&b,
                     tr_text(S("It gets nothing new from then on, and the others get a new key by "
                               "themselves. What it has it keeps. If you lost it, change your "
                               "passwords too.")));
        else if (d->late)
            buf_puts(&b, tr_text(S("Gets the new key by itself when it is on again.")));
        else {
            buf_puts(&b, tr_text(S("Last changed something ")));
            put_ago(&b, d->when);
        }
        if (d->me && g_ui.naming) {
            Element* line = add(add(m, T_div, "set"), T_div, "line");
            Element* in   = add(line, T_input, "called");
            el_set(in, A_type, S("text"));
            el_set(in, ATOM("aria-label"), tr_text(S("Name of this device")));
            el_set(in, A_value, str_c(s->name));
            put_button(line, "btn", "named", "Save");
            put_button(line, "btn alt", "drop", "Cancel");
            buf_free(&b);
            continue;
        }
        Element* line = page_row(m, str_c(d->name ? d->name : ""), buf_str(&b));
        if (d->me)
            put_button(line, "btn alt", "name", "Rename");
        else {
            if (asks)
                put_button(line, "btn alt", "drop", "Cancel");
            set_data(
                put_button(line, asks ? "btn grave" : "btn alt", asks ? "remove" : "ask", "Remove"),
                "data-id", "%llx", (unsigned long long)id);
        }
        buf_free(&b);
    }
}

/**
 * Append a text as a picture code.
 * @param m (Element*)
 * @param words (Str)
 * @return (void)
 */
static void put_code(Element* m, Str words) {
    QrCode qr;
    if (!qr_make(words, &qr))
        return;
    const int n = (qr.n + 2 * QR_EDGE) * QR_DOT;
    Surface* s  = surface_new(n, n);
    if (!s)
        return;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) {
            const int r = y / QR_DOT - QR_EDGE, c = x / QR_DOT - QR_EDGE;
            const bool in            = r >= 0 && c >= 0 && r < qr.n && c < qr.n;
            s->px[y * s->stride + x] = in && qr.dark[r][c] ? 0xff000000u : 0xffffffffu;
        }
    Buf url = {0};
    surface_url(s, &url);
    image(m, "qr", buf_str(&url));
    el_set(as_el(m->n.last), A_alt, tr_text(S("The twelve words as a picture code")));
    secret_free(&url);
    OPENSSL_cleanse(&qr, sizeof qr);
    surface_free(s);
}

/**
 * Append the way for another device to join, and the words if they are asked for.
 * @param m (Element*)
 * @return (void)
 */
static void put_invite(Element* m) {
    Buf words = {0};
    say(m, T_h2, NULL, S("Add a device"));
    if (!g_ui.words || vault_locked() || !sync_words_now(&words)) {
        g_ui.words = false;
        put_button(
            page_row(m, S("Twelve words let another device in"),
                     S("Open this page there, choose the same folder and enter them. Whoever "
                       "has the words and the folder can read everything in it.")),
            "btn", "words", "Show Words");
        put_bad(m);
        return;
    }
    say(m, T_p, NULL,
        S("On the other device, open this page, choose the same folder and enter these words. A "
          "phone can read them out of the picture. Write them down if you like, but not into a "
          "file in the same folder."));
    Element* code = add(m, T_div, "code");
    put_code(code, buf_str(&words));
    Element* list = add(code, T_ol, "words");
    char n[8];
    for (size_t i = 0, k = 1; i < words.n; k++) {
        Str rest      = str_sub(buf_str(&words), i, words.n);
        ptrdiff_t gap = str_find_ch(rest, ' ');
        Str word      = gap < 0 ? rest : str_sub(rest, 0, (size_t)gap);
        Element* li   = add(list, T_li, NULL);
        snprintf(n, sizeof n, "%d", (int)k);
        say(li, T_span, "k", str_c(n));
        text(li, word);
        i += word.n + 1;
    }
    put_button(add(m, T_div, "line"), "btn alt", "drop", "Hide Words");
    secret_free(&words);
}

/**
 * Append the end of it.
 * @param m (Element*)
 * @return (void)
 */
static void put_end(Element* m) {
    say(m, T_h2, NULL, S("Stop"));
    Element* line = page_row(
        m, S("Stop syncing on this device"),
        S("Its files in the folder are deleted. Everything that is here stays here, and the "
          "other devices go on."));
    if (g_ui.leaving)
        put_button(line, "btn alt", "drop", "Cancel");
    put_button(line, g_ui.leaving ? "btn grave" : "btn alt", g_ui.leaving ? "end" : "leave",
               g_ui.leaving ? "Stop Syncing" : "Stop\xE2\x80\xA6");
}

/**
 * Append what is said when this device cannot go on by itself.
 * @param m (Element*)
 * @param state (SyncState)
 * @return (void)
 */
static void put_trouble(Element* m, SyncState state) {
    if (state == SYNC_NEW_KEY) {
        say(m, T_h2, NULL, S("There are new words"));
        say(m, T_p, NULL,
            S("Two devices changed the key at the same time, or this one was away when it was "
              "changed. Enter the words that another device shows now."));
        put_words_field(m, "again");
        return;
    }
    if (state == SYNC_REMOVED) {
        say(m, T_h2, NULL, S("This device was removed"));
        say(m, T_p, NULL,
            S("Another device of yours removed this one, so nothing is exchanged any more. "
              "Everything that is here stays here. To come back, begin anew with the words."));
    } else {
        say(m, T_h2, NULL, S("The key cannot be read"));
        say(m, T_p, NULL,
            S("The system does not give out the key of this device, so nothing is exchanged. Open "
              "the browser again and allow it, or begin anew with the words of another device."));
    }
    put_button(add(m, T_div, "line"), "btn", "end", "Begin Anew");
}

/**
 * Fill the page.
 * @param m (Element*) its main, empty
 * @return (void)
 */
static void fill(Element* m) {
    SyncStatus s;
    sync_status(&s);
    say(m, T_h1, NULL, S("Sync"));
    say(m, T_p, "dim",
        S("Your bookmarks, spaces, pinned tabs and settings on all your own devices, encrypted "
          "with a key that only they have. There is no account and no server of ours."));
    if (s.state == SYNC_OFF) {
        put_begin(m);
        return;
    }
    if (s.state >= SYNC_NO_KEY) {
        put_trouble(m, s.state);
        return;
    }
    put_state(m, &s);
    put_devices(m, &s);
    put_invite(m);
    put_end(m);
}

/**
 * Build about:sync.
 * @param o (Doc*)
 * @return (void)
 */
void page_sync(Doc* o) {
    begin_with(o->page);
    page_form_look(o);
    fill(page_head(o, S("Sync")));
    library_listen(o->page, LIB_SYNC);
}

/**
 * Return the main element of a page.
 * @param p (Page*)
 * @return (Element*) or NULL
 */
Element* page_main(Page* p) {
    Element* root = doc_element(page_document(p));
    for (Node* n = root ? &root->n : NULL; n; n = node_next(n, &root->n))
        if (el_is(n, T_main))
            return (Element*)n;
    return NULL;
}

/**
 * Fill a page again, and keep the focus where it was or put it into the field.
 * @param p (Page*)
 * @param into (void (*)(Element*)) fills its main
 * @param typing (bool) a field, if there is one, gets the focus
 * @return (void)
 */
void page_form_again(Page* p, void (*into)(Element*), bool typing) {
    Element *m = page_main(p), *had = page_focused(p), *to = NULL;
    bool field = false;
    if (!m)
        return;
    char* act = str_dupz(had ? get_data(had, "data-do") : S(""));
    while (m->n.first)
        node_remove(m->n.first);
    into(m);
    for (Node* n = &m->n; n; n = node_next(n, &m->n)) {
        if (!is_el(n))
            continue;
        const bool writes = typing && (el_is(n, T_textarea) || el_is(n, T_input));
        if (writes || (!to && *act && str_eq(get_data((Element*)n, "data-do"), str_c(act))))
            to = (Element*)n;
        field |= writes;
    }
    if (to && (had || field))
        page_set_focus(p, to, false);
    free(act);
}

/**
 * plat_open_panel callback: note the folder, or the one that is ours in it.
 * @param ud (void*)
 * @param path (Str)
 * @return (void)
 */
static void on_folder(void* ud, Str path) {
    Buf b = {0};
    while (path.n > 1 && path.p[path.n - 1] == '/')
        path.n--;
    buf_puts(&b, path);
    buf_putc(&b, 0);
    if (!sync_has_group(b.p) && !str_ends(path, S("/" OWN_FOLDER))) {
        b.n--;
        buf_puts(&b, S("/" OWN_FOLDER));
        buf_putc(&b, 0);
    }
    free(g_ui.folder);
    g_ui.folder = str_dupz(str_c(b.p));
    g_ui.used   = sync_has_group(b.p);
    buf_free(&b);
}

/**
 * Begin with the folder that was chosen.
 * @param folder (const char*)
 * @param root (const u8*) or NULL for a new group
 * @return (void)
 */
static void begin(const char* folder, const u8* root) {
    static const char* const why[] = {
        [SYNC_BAD_FOLDER]  = "This folder cannot be used. Choose another one.",
        [SYNC_WRONG_WORDS] = "These words belong to another folder, or the files are not there "
                             "yet. Look whether your other device has finished, and try again.",
        [SYNC_NO_STORE]    = "The system did not store the key, so nothing was begun."};
    const SyncAnswer is = sync_begin(folder, root);
    if (is == SYNC_JOINED)
        begin_with(g_ui.page);
    else
        g_ui.bad = why[is];
}

/**
 * Join a group with the words that were typed.
 * @param m (Element*)
 * @param folder (const char*)
 * @return (bool) false: g_ui.bad says why not
 */
static bool join(Element* m, const char* folder) {
    u8 root[SYNC_ROOT];
    Element* in = part_of(m, "typed");
    const int n = in ? sync_words_read(control_value(in), root) : -1;
    if (n == 0) {
        begin(folder, root);
        OPENSSL_cleanse(root, sizeof root);
        return !g_ui.bad;
    }
    if (n > 0)
        snprintf(g_ui.why, sizeof g_ui.why, tr("Word %d is not one of the words that are used."),
                 n);
    g_ui.bad = n > 0     ? g_ui.why
               : n == -1 ? "These are not twelve words."
                         : "One of the words is wrong: they do not fit together.";
    return false;
}

/**
 * Do what a button says that is about beginning.
 * @param m (Element*)
 * @param act (Str)
 * @return (bool) true: what was typed has to stay, only the message is new
 */
static bool act_begin(Element* m, Str act) {
    if (str_eq(act, S("folder")))
        plat_open_panel(app_front(), false, true, S(""), on_folder, NULL);
    else if (str_eq(act, S("start")) && g_ui.folder)
        begin(g_ui.folder, NULL);
    else if (str_eq(act, S("join")) && g_ui.folder)
        return !join(m, g_ui.folder);
    else if (str_eq(act, S("again"))) {
        SyncStatus s;
        sync_status(&s);
        return s.folder && !join(m, s.folder);
    }
    return false;
}

/**
 * Do what a button says once it is set up.
 * @param m (Element*)
 * @param b (const Element*) the button
 * @param act (Str)
 * @return (void)
 */
static void act_on(Element* m, const Element* b, Str act) {
    if (str_eq(act, S("now")))
        sync_now();
    else if (str_eq(act, S("history")) || str_eq(act, S("passwords"))) {
        const bool on = str_eq(get_data(b, "data-on"), S("1"));
        if (act.p[0] != 'p' || !on || vault_unlock("sync your passwords"))
            sync_choose(act.p[0], on);
    } else if (str_eq(act, S("words"))) {
        g_ui.words = vault_unlock("show the words that let another device in");
        g_ui.bad   = g_ui.words ? NULL : "The words stay hidden.";
    } else if (str_eq(act, S("name")))
        g_ui.naming = true;
    else if (str_eq(act, S("named"))) {
        Element* in = part_of(m, "called");
        if (in)
            sync_rename(control_value(in));
    } else if (str_eq(act, S("ask")))
        g_ui.removing = id_of(get_data(b, "data-id"));
    else if (str_eq(act, S("remove"))) {
        if (!sync_remove(id_of(get_data(b, "data-id"))))
            g_ui.bad = "The device was not removed: the folder cannot be written now.";
    } else if (str_eq(act, S("leave")))
        g_ui.leaving = true;
    else if (str_eq(act, S("end")))
        sync_end();
}

/**
 * Handle an event in about:sync.
 * @param ev (const LiveEvent*)
 * @return (bool) true: the page has dealt with it
 */
bool sync_event(const LiveEvent* ev) {
    static const char* const starts[] = {"folder", "start", "join", "again"};
    Element *m = page_main(ev->page), *b = ev->button;
    Str act = ev->act;
    if (!m)
        return false;
    if (str_eq(ev->type, S("keydown")) && ev->target &&
        (el_is(&ev->target->n, T_textarea) || el_is(&ev->target->n, T_input))) {
        SyncStatus s;
        sync_status(&s);
        if (str_eq(ev->key, S("Escape")))
            act = S("drop");
        else if (str_eq(ev->key, S("Enter")))
            act = s.state == SYNC_OFF ? S("join") : g_ui.naming ? S("named") : S("again");
        else
            return false;
    } else if (!str_eq(ev->type, S("click")) || !act.n)
        return false;
    Element* typed = part_of(m, "typed");
    char* text     = str_dupz(typed ? control_value(typed) : S(""));
    char* what     = str_dupz(act);
    bool starting = false, keep = false;
    for (size_t i = 0; i < ARRAY_LEN(starts); i++)
        starting |= str_eq(act, str_c(starts[i]));
    g_ui.page = ev->page;
    g_ui.bad  = NULL;
    if (starting)
        keep = act_begin(m, str_c(what));
    else {
        g_ui.naming = g_ui.leaving = false;
        g_ui.removing              = 0;
        if (str_eq(act, S("drop")))
            begin_with(ev->page);
        else
            act_on(m, b, str_c(what));
    }
    page_form_again(ev->page, fill, true);
    if (keep && (typed = part_of(m, "typed")))
        control_set_value(typed, str_c(text));
    OPENSSL_cleanse(text, strlen(text));
    free(text);
    free(what);
    return true;
}

/**
 * Show how it goes now, unless something is being typed.
 * @param p (Page*)
 * @return (void)
 */
void sync_refresh(Page* p) {
    Element* m = page_main(p);
    if (m && !part_of(m, "typed") && !part_of(m, "called"))
        page_form_again(p, fill, true);
}

/**
 * Note that the page about it shows something old.
 * @return (void)
 */
void sync_page_stale(void) { pages_touch(LIB_SYNC); }
