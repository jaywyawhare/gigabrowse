#include "drive.h"
#include "mirror.h"
#include <stdio.h>

/**
 * Print one line about an element.
 * @param depth (int)
 * @param role (const char*)
 * @param label (Str)
 * @param value (Str)
 * @param r (Rect)
 * @param focused (bool)
 * @param selected (bool)
 * @return (void)
 */
static void line(int depth, const char* role, Str label, Str value, Rect r, bool focused,
                 bool selected) {
    value = str_cut(value, 60);
    printf("ax %*s%s \"" STR_FMT "\" value=\"" STR_FMT "\" %.0fx%.0f%s%s\n", depth * 2, "", role,
           STR_ARG(label), STR_ARG(value), r.w, r.h, focused ? " focused" : "",
           selected ? " selected" : "");
}

/**
 * Return the value of an item of a page: its text, its state or its level.
 * @param it (const WebAxItem*)
 * @param store (char[4]) for a number
 * @return (Str) empty when it has none
 */
static Str web_value(const WebAxItem* it, char store[4]) {
    int n = it->role == WAX_HEADING ? it->level : it->on;
    if (it->role == WAX_HEADING || webax_has_state(it))
        return str_n(store, (size_t)snprintf(store, 4, "%d", n % 100));
    return webax_has_value(it) ? str_c(it->value) : S("");
}

/**
 * Print the items of the page, those that are in one below it.
 * @param w (Win*)
 * @param depth (int)
 * @return (void)
 */
static void dump_page(Win* w, int depth) {
    Page* p = win_tab(w) ? win_tab(w)->page : NULL;
    WebAx v = {0};
    if (!p || app.in_page)
        return;
    app.in_page++;
    webax_collect(p, &v);
    app.in_page--;
    for (size_t i = 0; i < MIN(v.n, 1000); i++) {
        const WebAxItem* it = &v.p[i];
        char store[4];
        int in = 0;
        for (int up = it->up; up >= 0; up = v.p[up].up)
            in++;
        line(depth + in, webax_role(it), it->role == WAX_TEXT ? S("") : str_c(it->label),
             web_value(it, store), webax_rect(w, it), it->focused && w->focus == FOCUS_PAGE,
             it->is & WAS_SELECTED);
    }
    webax_free(&v);
}

/**
 * Print an element and those below it.
 * @param w (Win*)
 * @param h (HitId) kind H_NONE for the window
 * @param depth (int)
 * @return (void)
 */
static void dump(Win* w, HitId h, int depth) {
    Buf name = {0}, value = {0};
    HitIds kids = {0};
    if (h.kind) {
        int on = ax_on(w, h);
        ax_name(w, h, &name);
        if (on >= 0)
            buf_putc(&value, (char)('0' + on));
        else
            ax_text(w, h, &value);
        line(depth, ax_role_of(w, h), buf_str(&name), buf_str(&value),
             mirror_rect(w, ax_rect(w, h)), ax_has_focus(w, h), ax_selected(w, h));
    } else
        line(depth, "AXGroup", S(""), S(""), (Rect){0, 0, w->w, w->h}, false, false);
    for (int n = 0; h.kind && n < AX__N; n++)
        if (ax_action(w, h, n))
            printf("ax %*s- %s\n", depth * 2, "", ax_action(w, h, n));
    buf_free(&name);
    buf_free(&value);
    if (h.kind == H_PAGE) {
        dump_page(w, depth + 1);
        return;
    }
    if (depth < 6)
        ax_kids(w, h, &kids);
    for (size_t i = 0; i < kids.n; i++)
        dump(w, kids.p[i], depth + 1);
    vec_free(&kids);
}

/**
 * Find a control by its label.
 * @param w (Win*)
 * @param from (HitId)
 * @param label (Str)
 * @param depth (int)
 * @return (HitId) kind H_NONE when there is none
 */
static HitId find(Win* w, HitId from, Str label, int depth) {
    HitIds kids = {0};
    HitId got   = {0};
    ax_kids(w, from, &kids);
    for (size_t i = 0; i < kids.n && !got.kind; i++) {
        Buf b = {0};
        ax_name(w, kids.p[i], &b);
        if (str_eq(buf_str(&b), label))
            got = kids.p[i];
        buf_free(&b);
        if (!got.kind && depth < 6)
            got = find(w, kids.p[i], label, depth + 1);
    }
    vec_free(&kids);
    return got;
}

/**
 * Press or focus an item of the page by its label.
 * @param w (Win*)
 * @param label (Str)
 * @param focus (bool)
 * @return (bool) false when it is not there
 */
static bool touch_page(Win* w, Str label, bool focus) {
    Page* p = win_tab(w) ? win_tab(w)->page : NULL;
    WebAx v = {0};
    if (!p || app.in_page)
        return false;
    app.in_page++;
    webax_collect(p, &v);
    app.in_page--;
    size_t i = 0;
    while (i < v.n && (v.p[i].role == WAX_TEXT || !str_eq(str_c(v.p[i].label), label)))
        i++;
    bool there = i < v.n;
    if (there && !v.p[i].disabled)
        win_web_press(w, v.p[i].node, focus);
    webax_free(&v);
    return there;
}

/**
 * Do something to a control as assistive technology does.
 * @param w (Win*)
 * @param arg (const char*) "focus", or the name of an action, and the label of the control
 * @return (void)
 */
static void act(Win* w, const char* arg) {
    static const char* const names[] = {"cbAxClose", "cbAxPin", "cbAxSplit", "cbAxUp", "cbAxDown"};
    char what[60] = "", label[200] = "";
    sscanf(arg, "%59s %199[^\n]", what, label);
    HitId h    = find(w, (HitId){0}, str_c(label), 0);
    bool focus = !strcmp(what, "focus"), press = !strcmp(what, "accessibilityPerformPress"),
         done = h.kind || ((focus || press) && touch_page(w, str_c(label), focus)),
         stop = h.kind == H_AGENT && h.i == AG_STOP;
    if (!done)
        printf("axdo: no %s\n", label);
    if (!h.kind || (app.in_page && !stop)) {
        if (done && !h.kind)
            printf("axdo: 1\n");
        return;
    }
    if (focus && ax_can_focus(h))
        access_enter(w, h);
    if (focus)
        return;
    bool did = press;
    if (press)
        win_press(w, h);
    else if (!strcmp(what, "accessibilityPerformShowMenu")) {
        win_menu(w, h);
        did = true;
    }
    for (int i = 0; i < AX__N && !did; i++)
        did = !strcmp(what, names[i]) && ax_act(w, h, i);
    printf("axdo: %d\n", did);
}

/**
 * Print what assistive technology would see, or act as it does.
 * @param w (Win*)
 * @param what (const char*) ax, axpress or axdo
 * @param arg (const char*)
 * @return (void)
 */
void drive_ax(Win* w, const char* what, const char* arg) {
    if (!strcmp(what, "ax"))
        dump(w, (HitId){0}, 0);
    else if (!strcmp(what, "axdo"))
        act(w, arg);
    else if (!touch_page(w, str_c(arg), false))
        printf("axpress: no %s\n", arg);
    plat_wake();
}
