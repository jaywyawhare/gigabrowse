#include "controls.h"
#include "num.h"
#include "unicode.h"
#include "os.h"
#include <math.h>
#include <stdio.h>

ControlHooks control_hooks;
int control_quiet;

/**
 * Tell the host that the state of a control changed, unless a quiet query is running.
 * @param e (Element*)
 * @return (void)
 */
static void changed(Element* e) {
    if (!control_quiet && control_hooks.changed)
        control_hooks.changed(e);
}

/**
 * Return what kind of form control an element is, CTL_NONE when it is none.
 * @param e (const Element*)
 * @return (ControlType)
 */
ControlType control_type(const Element* e) {
    if (e->ns != NS_HTML)
        return CTL_NONE;
    switch (e->tag) {
    case T_textarea:
        return CTL_TEXTAREA;
    case T_select:
        return CTL_SELECT;
    case T_option:
        return CTL_OPTION;
    case T_button: {
        Str t = el_get(e, A_type);
        return str_ieq(t, S("reset"))    ? CTL_RESET
               : str_ieq(t, S("button")) ? CTL_BUTTON
                                         : CTL_SUBMIT;
    }
    case T_input:
        break;
    default:
        return CTL_NONE;
    }
    static const Str names[] = {
        {"", 0},    S("hidden"),   S("text"),           S("search"), S("tel"),
        S("url"),   S("email"),    S("password"),       S("date"),   S("month"),
        S("week"),  S("time"),     S("datetime-local"), S("number"), S("range"),
        S("color"), S("checkbox"), S("radio"),          S("file"),   S("submit"),
        S("image"), S("reset"),    S("button")};
    Str t = el_get(e, A_type);
    if (t.n)
        for (int i = CTL_HIDDEN; i <= CTL_BUTTON; i++)
            if (names[i].n == t.n && str_ieq(t, names[i]))
                return (ControlType)i;
    return CTL_TEXT;
}

/**
 * Tell whether the user types the value of this kind of control as text.
 * @param t (ControlType)
 * @return (bool)
 */
bool control_is_text(ControlType t) {
    return (t >= CTL_TEXT && t <= CTL_NUMBER) || t == CTL_TEXTAREA;
}

/**
 * Tell whether selectionStart and its relatives apply to this kind of control.
 * @param t (ControlType)
 * @return (bool)
 */
bool control_has_range(ControlType t) {
    return t == CTL_TEXT || t == CTL_SEARCH || t == CTL_TEL || t == CTL_URL || t == CTL_PASSWORD ||
           t == CTL_TEXTAREA;
}

/**
 * Tell whether the placeholder attribute applies to this kind of control.
 * @param t (ControlType)
 * @return (bool)
 */
bool control_has_placeholder(ControlType t) {
    return (t >= CTL_TEXT && t <= CTL_PASSWORD) || t == CTL_NUMBER || t == CTL_TEXTAREA;
}

/**
 * Tell whether the user may change a control: neither readonly nor disabled.
 * @param e (const Element*)
 * @return (bool)
 */
bool control_mutable(const Element* e) {
    const ControlType t = control_type(e);
    const bool applies  = t == CTL_NONE || t == CTL_TEXTAREA || (t >= CTL_TEXT && t <= CTL_NUMBER);
    return !(applies && el_has(e, A_readonly)) && !sel_is_disabled(e);
}

typedef enum { MODE_VALUE, MODE_DEFAULT, MODE_ON, MODE_FILE } ValueMode;

/**
 * Return which mode of the `value` IDL attribute a kind of control uses.
 * @param t (ControlType)
 * @return (ValueMode)
 */
static ValueMode mode_of(ControlType t) {
    switch (t) {
    case CTL_HIDDEN:
    case CTL_SUBMIT:
    case CTL_IMAGE:
    case CTL_RESET:
    case CTL_BUTTON:
        return MODE_DEFAULT;
    case CTL_CHECKBOX:
    case CTL_RADIO:
        return MODE_ON;
    case CTL_FILE:
        return MODE_FILE;
    default:
        return MODE_VALUE;
    }
}

static Map groups;

/**
 * Pack the root, form and name of a radio button's group into k and return it as a map key.
 * @param c (const Control*)
 * @param k (char[24])
 * @return (Str)
 */
static Str group_key(const Control* c, char k[24]) {
    memcpy(k, c->group, 16);
    memcpy(k + 16, &c->group_name, 4);
    memset(k + 20, 0, 4);
    return str_n(k, 24);
}

/**
 * Take a radio button out of the table of checked buttons.
 * @param c (Control*)
 * @return (void)
 */
static void group_forget(Control* c) {
    char k[24];
    if (!c->group_name)
        return;
    Str key = group_key(c, k);
    if (map_get(&groups, key) == c->el)
        map_del(&groups, key);
    c->group_name = 0;
}

/**
 * Free the chosen files of a control and leave the list empty.
 * @param c (Control*)
 * @return (void)
 */
static void files_free(Control* c) {
    for (size_t i = 0; i < c->files.n; i++) {
        free((char*)c->files.p[i].path.p);
        free((char*)c->files.p[i].name.p);
        free((char*)c->files.p[i].type.p);
        free((char*)c->files.p[i].bytes.p);
    }
    vec_free(&c->files);
}

/**
 * Free the state of a control; called when its element dies.
 * @param p (void*)
 * @return (void)
 */
static void control_free(void* p) {
    Control* c = p;
    group_forget(c);
    if (c->edit_free)
        c->edit_free(c->edit);
    buf_free(&c->text);
    buf_free(&c->value);
    free((char*)c->committed.p);
    files_free(c);
    free(c);
}

/**
 * Return the state of a control without creating it, or NULL.
 * @param e (const Element*)
 * @return (Control*)
 */
static Control* peek(const Element* e) { return control_type(e) == CTL_NONE ? NULL : e->data; }

/**
 * Carry a control over to its current type when the type attribute has changed.
 * @param c (Control*)
 * @return (void)
 */
static void sync_type(Control* c) {
    ControlType t = control_type(c->el), was = c->type;
    if (t == was || control_quiet)
        return;
    control_type_changed(c->el, was);
}

/**
 * Return the state of a control, created on first use; NULL when e is no form control.
 * @param e (Element*)
 * @return (Control*)
 */
Control* control_of(Element* e) {
    ControlType t = control_type(e);
    if (t == CTL_NONE)
        return NULL;
    Control* c = e->data;
    if (!c) {
        c            = xcalloc(1, sizeof *c);
        c->el        = e;
        c->type      = t;
        e->data      = c;
        e->data_free = control_free;
        if (t == CTL_OPTION || t == CTL_CHECKBOX || t == CTL_RADIO) {
            c->on = c->on_attr = el_has(e, t == CTL_OPTION ? A_selected : A_checked);
            if (c->on && !(e->state & EL_CHECKED)) {
                if (control_quiet)
                    e->state |= EL_CHECKED;
                else
                    el_set_state(e, EL_CHECKED, true);
            }
        }
    } else
        sync_type(c);
    return c;
}

/**
 * Read min to max digits at *at into *out and step over them; false when there are too few.
 * @param s (Str)
 * @param at (size_t*)
 * @param min (size_t)
 * @param max (size_t)
 * @param out (int*)
 * @return (bool)
 */
static bool digits(Str s, size_t* at, size_t min, size_t max, int* out) {
    size_t n = 0;
    i64 v    = 0;
    while (*at < s.n && n < max && ch_digit(s.p[*at])) {
        if (v < 100000000)
            v = v * 10 + (s.p[*at] - '0');
        ++*at;
        n++;
    }
    *out = (int)v;
    return n >= min;
}

/**
 * Step over the character c at *at; false when something else is there.
 * @param s (Str)
 * @param at (size_t*)
 * @param c (char)
 * @return (bool)
 */
static bool lit(Str s, size_t* at, char c) {
    if (*at >= s.n || s.p[*at] != c)
        return false;
    ++*at;
    return true;
}

/**
 * Tell whether y is a leap year of the Gregorian calendar.
 * @param y (int)
 * @return (bool)
 */
static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

/**
 * Return the number of days of month m, 1 to 12, in year y.
 * @param y (int)
 * @param m (int)
 * @return (int)
 */
static int month_days(int y, int m) {
    static const u8 d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && leap(y) ? 29 : d[m - 1];
}

/**
 * Parse a month string (yyyy-mm) at *at; false when it is not valid.
 * @param s (Str)
 * @param at (size_t*)
 * @param y (int*)
 * @param m (int*)
 * @return (bool)
 */
static bool month_at(Str s, size_t* at, int* y, int* m) {
    return digits(s, at, 4, 9, y) && *y > 0 && *y <= 275760 && lit(s, at, '-') &&
           digits(s, at, 2, 2, m) && *m >= 1 && *m <= 12;
}

/**
 * Parse a date string (yyyy-mm-dd) at *at; false when there is no such day.
 * @param s (Str)
 * @param at (size_t*)
 * @return (bool)
 */
static bool date_at(Str s, size_t* at) {
    int y, m, d;
    return month_at(s, at, &y, &m) && lit(s, at, '-') && digits(s, at, 2, 2, &d) && d >= 1 &&
           d <= month_days(y, m);
}

/**
 * Parse a week string (yyyy-Www) at *at; false when the year has no such ISO week.
 * @param s (Str)
 * @param at (size_t*)
 * @return (bool)
 */
static bool week_at(Str s, size_t* at) {
    int y, w;
    if (!digits(s, at, 4, 9, &y) || y < 1 || y > 275760 || !lit(s, at, '-') || !lit(s, at, 'W') ||
        !digits(s, at, 2, 2, &w) || w < 1)
        return false;
    int py = y - 1, dow = (y + py / 4 - py / 100 + py / 400) % 7;
    return w <= (dow == 4 || (dow == 3 && leap(y)) ? 53 : 52);
}

/**
 * Parse a time string (hh:mm, optional seconds and fraction) at *at; false when not valid.
 * @param s (Str)
 * @param at (size_t*)
 * @return (bool)
 */
static bool time_at(Str s, size_t* at) {
    int h, m, x;
    if (!digits(s, at, 2, 2, &h) || h > 23 || !lit(s, at, ':') || !digits(s, at, 2, 2, &m) ||
        m > 59)
        return false;
    if (!lit(s, at, ':'))
        return true;
    if (!digits(s, at, 2, 2, &x) || x > 59)
        return false;
    return !lit(s, at, '.') || digits(s, at, 1, 3, &x);
}

/**
 * Append s to out if it is valid for a date or time control of type t, else return false.
 * @param t (ControlType)
 * @param s (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool valid_date_like(ControlType t, Str s, Buf* out) {
    size_t at = 0;
    int y, m;
    bool ok = false;
    switch (t) {
    case CTL_DATE:
        ok = date_at(s, &at);
        break;
    case CTL_MONTH:
        ok = month_at(s, &at, &y, &m);
        break;
    case CTL_WEEK:
        ok = week_at(s, &at);
        break;
    case CTL_TIME:
        ok = time_at(s, &at);
        break;
    default:
        ok = date_at(s, &at) && (lit(s, &at, 'T') || lit(s, &at, ' ')) && time_at(s, &at);
        break;
    }
    if (!ok || at != s.n)
        return false;
    if (t != CTL_DATETIME) {
        buf_puts(out, s);
        return true;
    }
    ptrdiff_t c = str_find_ch(s, ':');
    size_t tm = (size_t)c - 2, end = s.n;
    buf_puts(out, str_sub(s, 0, tm - 1));
    buf_putc(out, 'T');
    if (str_find_ch(s, '.') >= 0) {
        while (s.p[end - 1] == '0')
            end--;
        if (s.p[end - 1] == '.')
            end--;
    }
    if (end - tm == 8 && !memcmp(s.p + end - 3, ":00", 3))
        end -= 3;
    buf_puts(out, str_sub(s, tm, end));
    return true;
}

/**
 * Parse a valid floating-point number of HTML; false when s is not exactly one or is not finite.
 * @param s (Str)
 * @param out (f64*)
 * @return (bool)
 */
bool valid_number(Str s, f64* out) {
    size_t i = 0, d = 0, used;
    if (i < s.n && s.p[i] == '-')
        i++;
    size_t from = i;
    while (i < s.n && ch_digit(s.p[i])) {
        i++;
        d++;
    }
    if (i < s.n && s.p[i] == '.') {
        size_t f = 0;
        i++;
        while (i < s.n && ch_digit(s.p[i])) {
            i++;
            f++;
        }
        if (!f)
            return false;
        d += f;
    }
    if (!d)
        return false;
    if (i < s.n && (s.p[i] == 'e' || s.p[i] == 'E')) {
        size_t x = 0;
        i++;
        if (i < s.n && (s.p[i] == '+' || s.p[i] == '-'))
            i++;
        while (i < s.n && ch_digit(s.p[i])) {
            i++;
            x++;
        }
        if (!x)
            return false;
    }
    if (i != s.n)
        return false;
    f64 v = num_parse(s.p + from, s.n - from, false, &used);
    if (!isfinite(v))
        return false;
    *out = from ? -v : v;
    return true;
}

/**
 * Append v as JavaScript would print it; negative zero gives 0.
 * @param v (f64)
 * @param out (Buf*)
 * @return (void)
 */
void number_put(f64 v, Buf* out) {
    char b[NUM_BUF];
    int n = num_to_str(v == 0 ? 0 : v, 10, b);
    buf_put(out, b, (size_t)n);
}

/**
 * Return min, max, step and step base of a numeric control; step 0 stands for "any".
 * @param e (const Element*)
 * @return (NumLimits)
 */
NumLimits control_limits(const Element* e) {
    NumLimits l = {.min = 0, .max = 100, .step = 1};
    bool range  = control_type(e) == CTL_RANGE;
    f64 v;
    if (valid_number(el_get(e, A_min), &v)) {
        l.min     = v;
        l.has_min = true;
    }
    if (valid_number(el_get(e, A_max), &v)) {
        l.max     = v;
        l.has_max = true;
    }
    if (range)
        l.has_min = l.has_max = true;
    if (range && l.max < l.min)
        l.max = l.min;
    Str st = el_get(e, A_step);
    if (str_ieq(st, S("any")))
        l.step = 0;
    else if (valid_number(st, &v) && v > 0)
        l.step = v;
    if (valid_number(el_get(e, A_min), &v) || valid_number(el_get(e, A_value), &v))
        l.base = v;
    return l;
}

/**
 * Return the allowed value nearest to v: inside the range and on a step where one fits.
 * @param l (const NumLimits*)
 * @param v (f64)
 * @return (f64)
 */
f64 number_snap(const NumLimits* l, f64 v) {
    if (l->has_max && v > l->max)
        v = l->max;
    if (l->has_min && v < l->min)
        v = l->min;
    if (l->step <= 0)
        return v;
    f64 k = floor((v - l->base) / l->step + 0.5 + 1e-9), r = l->base + k * l->step;
    if (l->has_max && r > l->max + 1e-9 * fabs(l->max))
        r = l->base + (k - 1) * l->step;
    if (l->has_min && r < l->min - 1e-9 * fabs(l->min))
        r = l->base + (k + 1) * l->step;
    if (l->has_max && r > l->max + 1e-9 * fabs(l->max))
        return v;
    for (int d = 0; d <= 12; d++) {
        f64 p = pow(10, d), s = l->step * p, b = l->base * p;
        if (fabs(s - round(s)) < 1e-6 && fabs(b - round(b)) < 1e-6)
            return round(r * p) / p;
    }
    return r;
}

/**
 * Append v without its CR and LF characters.
 * @param out (Buf*)
 * @param v (Str)
 * @return (void)
 */
static void put_no_breaks(Buf* out, Str v) {
    for (size_t i = 0; i < v.n; i++)
        if (v.p[i] != '\n' && v.p[i] != '\r')
            buf_putc(out, v.p[i]);
}

/**
 * Append v with CR and CRLF turned into LF.
 * @param out (Buf*)
 * @param v (Str)
 * @return (void)
 */
static void put_lf(Buf* out, Str v) {
    for (size_t i = 0; i < v.n; i++)
        if (v.p[i] != '\r')
            buf_putc(out, v.p[i]);
        else {
            buf_putc(out, '\n');
            if (i + 1 < v.n && v.p[i + 1] == '\n')
                i++;
        }
}

/**
 * Append v without line breaks and without whitespace at its ends.
 * @param out (Buf*)
 * @param v (Str)
 * @return (void)
 */
static void put_trimmed(Buf* out, Str v) {
    Buf b = {0};
    put_no_breaks(&b, v);
    buf_puts(out, str_trim(buf_str(&b)));
    buf_free(&b);
}

/**
 * Append v after the value sanitization algorithm of the control's type.
 * @param e (const Element*)
 * @param v (Str)
 * @param out (Buf*)
 * @return (void)
 */
void control_sanitize(const Element* e, Str v, Buf* out) {
    f64 d;
    ControlType t = control_type(e);
    switch (t) {
    case CTL_TEXT:
    case CTL_SEARCH:
    case CTL_TEL:
    case CTL_PASSWORD:
        put_no_breaks(out, v);
        break;
    case CTL_URL:
        put_trimmed(out, v);
        break;
    case CTL_EMAIL:
        if (!el_has(e, A_multiple)) {
            put_trimmed(out, v);
            break;
        }
        for (;;) {
            ptrdiff_t c = str_find_ch(v, ',');
            put_trimmed(out, c < 0 ? v : str_sub(v, 0, (size_t)c));
            if (c < 0)
                break;
            buf_putc(out, ',');
            v = str_sub(v, (size_t)c + 1, v.n);
        }
        break;
    case CTL_DATE:
    case CTL_MONTH:
    case CTL_WEEK:
    case CTL_TIME:
    case CTL_DATETIME:
        valid_date_like(t, v, out);
        break;
    case CTL_NUMBER:
        if (valid_number(v, &d))
            buf_puts(out, v);
        break;
    case CTL_RANGE: {
        NumLimits l = control_limits(e);
        bool ok     = valid_number(v, &d);
        f64 r       = number_snap(&l, ok ? d : l.min + (l.max - l.min) / 2);
        if (ok && r == d)
            buf_puts(out, v);
        else
            number_put(r, out);
        break;
    }
    case CTL_COLOR:
        css_control_color(v, el_has(e, ATOM("alpha")),
                          str_ieq(el_get(e, ATOM("colorspace")), S("display-p3")), out);
        break;
    case CTL_TEXTAREA:
        put_lf(out, v);
        break;
    default:
        buf_puts(out, v);
        break;
    }
}

/**
 * Borrow a buffer as a string whose pointer is never NULL.
 * @param b (const Buf*)
 * @return (Str)
 */
static Str nonnull(const Buf* b) { return b->n ? buf_str(b) : S(""); }

/**
 * Append the data of the text nodes that are direct children of e.
 * @param e (const Element*)
 * @param out (Buf*)
 * @return (void)
 */
static void child_text(const Element* e, Buf* out) {
    for (Node* n = e->n.first; n; n = n->next)
        if (is_text(n))
            buf_puts(out, buf_str(&as_text(n)->data));
}

/**
 * Return the text shown in a control, dirty or default; valid until the control next changes.
 * @param e (Element*)
 * @return (Str)
 */
Str control_shown(Element* e) {
    Control* c = control_of(e);
    if (!c)
        return S("");
    if (c->dirty)
        return nonnull(&c->text);
    c->text.n = 0;
    if (e->tag == T_textarea) {
        Buf b = {0};
        child_text(e, &b);
        put_lf(&c->text, buf_str(&b));
        buf_free(&b);
    } else
        control_sanitize(e, el_get(e, A_value), &c->text);
    return nonnull(&c->text);
}

/**
 * Tell whether n sits below a script or img between it and top, which option text skips.
 * @param n (const Node*)
 * @param top (const Node*)
 * @return (bool)
 */
static bool script_child(const Node* n, const Node* top) {
    for (n = n->parent; n && n != top; n = n->parent)
        if (el_is(n, T_script) || el_is(n, T_img) || el_is_svg(n, T_script))
            return true;
    return false;
}

/**
 * Append the text of an option with whitespace stripped and collapsed.
 * @param o (Element*)
 * @param out (Buf*)
 * @return (void)
 */
void option_text(Element* o, Buf* out) {
    Buf b = {0};
    for (Node* n = o->n.first; n; n = node_next(n, &o->n))
        if (is_text(n) && !script_child(n, &o->n))
            buf_puts(&b, buf_str(&as_text(n)->data));
    bool space = false, any = false;
    for (size_t i = 0; i < b.n; i++) {
        if (ch_ws((u8)b.p[i])) {
            space = any;
            continue;
        }
        if (space)
            buf_putc(out, ' ');
        space = false;
        any   = true;
        buf_putc(out, b.p[i]);
    }
    buf_free(&b);
}

/**
 * Append the label of an option: its label attribute, or its text when that is empty.
 * @param o (Element*)
 * @param out (Buf*)
 * @return (void)
 */
void option_label(Element* o, Buf* out) {
    const Attr* l = el_attr_ns(o, 0, A_label);
    if (l && l->value.n)
        buf_puts(out, l->value);
    else
        option_text(o, out);
}

/**
 * Return the first selected option of a select, or NULL.
 * @param sel (Element*)
 * @return (Element*)
 */
static Element* picked(Element* sel) {
    for (Element* o = select_next(sel, NULL); o; o = select_next(sel, o))
        if (option_selected(o))
            return o;
    return NULL;
}

/**
 * Return the `value` IDL attribute of a control; valid until the control next changes.
 * @param e (Element*)
 * @return (Str)
 */
Str control_value(Element* e) {
    Control* c = control_of(e);
    if (!c)
        return S("");
    ControlType t = control_type(e);
    const Attr* a = el_attr_ns(e, 0, A_value);
    c->value.n    = 0;
    if (t == CTL_SELECT) {
        Element* o = picked(e);
        if (o)
            buf_puts(&c->value, control_value(o));
        return nonnull(&c->value);
    }
    if (t == CTL_OPTION) {
        if (a)
            return a->value.n ? a->value : S("");
        option_text(e, &c->value);
        return nonnull(&c->value);
    }
    switch (mode_of(t)) {
    case MODE_DEFAULT:
        return a && a->value.n ? a->value : S("");
    case MODE_ON:
        return a ? a->value.n ? a->value : S("") : S("on");
    case MODE_FILE:
        if (c->files.n) {
            buf_puts(&c->value, S("C:\\fakepath\\"));
            buf_puts(&c->value, c->files.p[0].name);
        }
        return nonnull(&c->value);
    default:
        break;
    }
    Str shown = control_shown(e);
    if (t == CTL_TEXTAREA)
        return shown;
    control_sanitize(e, shown, &c->value);
    return nonnull(&c->value);
}

/**
 * Replace the text of a control with a copy of s, which may point into it, and mark it dirty.
 * @param c (Control*)
 * @param s (Str)
 * @return (void)
 */
static void set_text(Control* c, Str s) {
    Buf b = {0};
    buf_puts(&b, s);
    buf_free(&c->text);
    c->text  = b;
    c->dirty = true;
}

/**
 * Store text the user has typed, unsanitized, and report the change.
 * @param e (Element*)
 * @param text (Str)
 * @return (void)
 */
void control_edited(Element* e, Str text) {
    Control* c = control_of(e);
    set_text(c, text);
    c->by_user = true;
    changed(e);
}

/**
 * Set the `value` IDL attribute, with the effect its mode has for this type.
 * @param e (Element*)
 * @param v (Str)
 * @return (void)
 */
void control_set_value(Element* e, Str v) {
    Control* c = control_of(e);
    if (!c)
        return;
    ControlType t = control_type(e);
    if (t == CTL_OPTION) {
        el_set(e, A_value, v);
        return;
    }
    if (t == CTL_SELECT) {
        Element* hit = NULL;
        for (Element* o = select_next(e, NULL); o && !hit; o = select_next(e, o))
            if (str_eq(control_value(o), v))
                hit = o;
        int i = 0;
        for (Element* o = select_next(e, NULL); o && o != hit; o = select_next(e, o))
            i++;
        select_set_index(e, hit ? i : -1);
        return;
    }
    switch (mode_of(t)) {
    case MODE_DEFAULT:
    case MODE_ON:
        el_set(e, A_value, v);
        return;
    case MODE_FILE:
        if (!v.n && c->files.n) {
            files_free(c);
            changed(e);
        }
        return;
    default:
        break;
    }
    Buf old = {0}, now = {0};
    buf_puts(&old, control_value(e));
    control_sanitize(e, v, &now);
    set_text(c, buf_str(&now));
    c->by_user = false;
    if (!str_eq(buf_str(&old), buf_str(&now))) {
        c->sel_start = c->sel_end = (u32)utf8_to_utf16_len(buf_str(&now));
        c->sel_dir                = 0;
    }
    buf_free(&old);
    buf_free(&now);
    changed(e);
}

/**
 * Update value, files and selection after the type changed, by the steps of the HTML Standard.
 * @param e (Element*)
 * @param was (ControlType)
 * @return (void)
 */
void control_type_changed(Element* e, ControlType was) {
    Control* c    = e->data;
    ControlType t = control_type(e);
    if (!c || t == CTL_NONE)
        return;
    c->type = t;
    c->secret |= was == CTL_PASSWORD;
    ValueMode from = mode_of(was), to = mode_of(t);
    if (from == MODE_VALUE && c->dirty && (to == MODE_DEFAULT || to == MODE_ON)) {
        if (c->text.n) {
            Buf b = {0};
            buf_puts(&b, buf_str(&c->text));
            el_set(e, A_value, buf_str(&b));
            buf_free(&b);
        }
    }
    if (from != MODE_VALUE || to != MODE_VALUE)
        c->dirty = false;
    if (from == MODE_FILE && to != MODE_FILE)
        files_free(c);
    if (c->dirty) {
        Buf b = {0};
        control_sanitize(e, buf_str(&c->text), &b);
        set_text(c, buf_str(&b));
        buf_free(&b);
    }
    if (!control_has_range(was) && control_has_range(t)) {
        c->sel_start = c->sel_end = 0;
        c->sel_dir                = 0;
    }
    if (t == CTL_RADIO && c->on)
        control_set_checked(e, true, c->on_dirty);
    changed(e);
}

/**
 * Copy value, checkedness and dirty flags to a clone: the cloning steps of form controls.
 * @param from (Element*)
 * @param to (Element*)
 * @return (void)
 */
void control_copy(Element* from, Element* to) {
    Control* a = peek(from);
    if (!a || control_type(to) == CTL_NONE)
        return;
    Control* b = control_of(to);
    if (a->dirty)
        set_text(b, buf_str(&a->text));
    b->dirty    = a->dirty;
    b->by_user  = a->by_user;
    b->on       = a->on;
    b->on_dirty = a->on_dirty;
    b->on_attr  = a->on_attr;
    to->state   = (to->state & ~(u32)(EL_CHECKED | EL_INDETERMINATE)) |
                  (from->state & EL_INDETERMINATE) | (b->on ? EL_CHECKED : 0);
}

/**
 * Run the reset algorithm: back to the state the markup gives, untouched by the user.
 * @param e (Element*)
 * @return (void)
 */
void control_reset(Element* e) {
    Control* c = control_of(e);
    if (!c)
        return;
    ControlType t = control_type(e);
    c->by_user = c->touched = false;
    free((char*)c->committed.p);
    c->committed     = (Str){0};
    c->has_committed = false;
    if (t == CTL_SELECT) {
        for (Element* o = select_next(e, NULL); o; o = select_next(e, o)) {
            Control* k = control_of(o);
            k->on = k->on_attr = el_has(o, A_selected);
            k->on_dirty        = false;
            el_set_state(o, EL_CHECKED, k->on);
        }
        c->none_ok = false;
        c->synced  = 0;
        changed(e);
        return;
    }
    if (t == CTL_CHECKBOX || t == CTL_RADIO) {
        control_set_checked(e, el_has(e, A_checked), false);
        c->on_attr = el_has(e, A_checked);
        el_set_state(e, EL_INDETERMINATE, false);
    }
    c->dirty     = false;
    c->sel_start = c->sel_end = 0;
    c->sel_dir                = 0;
    files_free(c);
    changed(e);
}

/**
 * Read the selection in UTF-16 units, clamped to the text; any of the outputs may be NULL.
 * @param e (Element*)
 * @param start (u32*)
 * @param end (u32*)
 * @param dir (int*)
 * @return (void)
 */
void control_range(Element* e, u32* start, u32* end, int* dir) {
    Control* c = control_of(e);
    u32 n = c && control_is_text(control_type(e)) ? (u32)utf8_to_utf16_len(control_shown(e)) : 0;
    if (c) {
        c->sel_end   = MIN(c->sel_end, n);
        c->sel_start = MIN(c->sel_start, c->sel_end);
    }
    if (start)
        *start = c ? c->sel_start : 0;
    if (end)
        *end = c ? c->sel_end : 0;
    if (dir)
        *dir = c ? c->sel_dir : 0;
}

/**
 * Select start..end, clamped to the text; false when nothing changed.
 * @param e (Element*)
 * @param start (u32)
 * @param end (u32)
 * @param dir (int)
 * @return (bool)
 */
bool control_set_range(Element* e, u32 start, u32 end, int dir) {
    u32 a, b;
    int d;
    control_range(e, &a, &b, &d);
    Control* c = control_of(e);
    if (!c)
        return false;
    u32 n = (u32)utf8_to_utf16_len(control_shown(e));
    end   = MIN(end, n);
    start = MIN(start, end);
    if (dir != 1 && dir != 2)
        dir = 0;
    if (a == start && b == end && d == dir)
        return false;
    c->sel_start = start;
    c->sel_end   = end;
    c->sel_dir   = (u8)dir;
    if (!control_quiet && control_hooks.changed)
        control_hooks.changed(e);
    return true;
}

/**
 * Replace the UTF-16 units start..end of a text control, then sanitize the whole value.
 * @param e (Element*)
 * @param start (u32)
 * @param end (u32)
 * @param with (Str)
 * @return (void)
 */
void control_replace(Element* e, u32 start, u32 end, Str with) {
    Control* c = control_of(e);
    if (!c || !control_is_text(control_type(e)))
        return;
    Str s    = control_shown(e);
    size_t a = utf16_to_bytes(s, start), b = MAX(a, utf16_to_bytes(s, end));
    Buf r = {0}, clean = {0};
    buf_puts(&r, str_sub(s, 0, a));
    buf_puts(&r, with);
    buf_puts(&r, str_sub(s, b, s.n));
    control_sanitize(e, buf_str(&r), &clean);
    set_text(c, buf_str(&clean));
    c->by_user = false;
    buf_free(&r);
    buf_free(&clean);
    changed(e);
}

/**
 * Return the form owner of e: from the hook, the form attribute or the ancestors; may be NULL.
 * @param e (Element*)
 * @return (Element*)
 */
static Element* form_of(Element* e) {
    if (control_hooks.form_owner)
        return control_hooks.form_owner(e);
    Str f = el_get(e, A_form);
    if (f.p && e->n.in_document) {
        Atom id    = f.n ? atom_find(f) : 0;
        Element* x = id ? doc_by_id(e->n.doc, id) : NULL;
        return x && el_is(&x->n, T_form) ? x : NULL;
    }
    for (Node* n = e->n.parent; n; n = n->parent)
        if (el_is(n, T_form))
            return (Element*)n;
    return NULL;
}

/**
 * Return the form owner of a control, or NULL.
 * @param e (Element*)
 * @return (Element*)
 */
Element* control_form(Element* e) { return form_of(e); }

typedef struct Group {
    Node* root;
    Element* form;
    Str name;
} Group;

/**
 * Describe the radio group of e in *g; false when it has no name and so no group.
 * @param e (Element*)
 * @param g (Group*)
 * @return (bool)
 */
static bool group_of(Element* e, Group* g) {
    g->name = el_get(e, A_name);
    if (!g->name.n)
        return false;
    g->form = form_of(e);
    g->root = node_root(&e->n);
    return true;
}

/**
 * Tell whether n is a radio button of group g; the caller has checked the tree.
 * @param n (Node*)
 * @param g (const Group*)
 * @return (bool)
 */
static bool in_group(Node* n, const Group* g) {
    return el_is(n, T_input) && str_eq(el_get((Element*)n, A_name), g->name) &&
           control_type((Element*)n) == CTL_RADIO && form_of((Element*)n) == g->form;
}

/**
 * Read checkedness without making or changing anything.
 * @param e (const Element*)
 * @param attr (Atom)
 * @return (bool)
 */
static bool raw_on(const Element* e, Atom attr) {
    const Control* c = e->data;
    bool has         = el_has(e, attr);
    return !c || (!c->on_dirty && c->on_attr != has) ? has : c->on;
}

/**
 * Set checkedness, the element state behind :checked, and report it if it changed.
 * @param c (Control*)
 * @param on (bool)
 * @return (void)
 */
static void put_on(Control* c, bool on) {
    if (c->on != on)
        c->el->n.doc->version++;
    c->on = on;
    if (control_quiet) {
        if (on)
            c->el->state |= EL_CHECKED;
        else
            c->el->state &= ~(u32)EL_CHECKED;
        return;
    }
    if (!!(c->el->state & EL_CHECKED) == on)
        return;
    el_set_state(c->el, EL_CHECKED, on);
    changed(c->el);
}

/**
 * Record e as the checked button of its group.
 * @param e (Element*)
 * @param g (const Group*)
 * @return (void)
 */
static void group_note(Element* e, const Group* g) {
    char k[24];
    Control* c = control_of(e);
    group_forget(c);
    c->group[0]   = g->root;
    c->group[1]   = g->form;
    c->group_name = atom(g->name);
    map_set(&groups, group_key(c, k), e);
}

/**
 * e has just become checked: the others of its group are not any more.
 * @param e (Element*)
 * @return (void)
 */
static void group_uncheck(Element* e) {
    Group g;
    if (!group_of(e, &g))
        return;
    for (Node* n = g.root; n; n = node_next(n, g.root))
        if (n != &e->n && in_group(n, &g) && raw_on((Element*)n, A_checked)) {
            Control* c = control_of((Element*)n);
            c->on_attr = el_has(c->el, A_checked);
            put_on(c, false);
        }
    group_note(e, &g);
}

/**
 * Follow a checked attribute that came or went, unless the checkedness is dirty.
 * @param e (Element*)
 * @return (void)
 */
static void sync_on(Element* e) {
    Control* c = control_of(e);
    bool has   = el_has(e, A_checked);
    if (c->on_attr == has)
        return;
    c->on_attr = has;
    if (c->on_dirty || c->on == has)
        return;
    put_on(c, has);
    if (has && !control_quiet && control_type(e) == CTL_RADIO)
        group_uncheck(e);
}

/**
 * Return the checkedness of an input; false for other elements.
 * @param e (Element*)
 * @return (bool)
 */
bool control_checked(Element* e) {
    if (!el_is(&e->n, T_input))
        return false;
    sync_on(e);
    return ((Control*)e->data)->on;
}

/**
 * Set checkedness and its dirty flag; a checked radio button unchecks the rest of its group.
 * @param e (Element*)
 * @param on (bool)
 * @param dirty (bool)
 * @return (void)
 */
void control_set_checked(Element* e, bool on, bool dirty) {
    if (!el_is(&e->n, T_input))
        return;
    sync_on(e);
    Control* c  = e->data;
    c->on_dirty = dirty;
    put_on(c, on);
    if (on && control_type(e) == CTL_RADIO)
        group_uncheck(e);
}

/**
 * Return the checked button of the group of e, or NULL; e must be a radio button.
 * @param e (Element*)
 * @return (Element*)
 */
Element* control_radio_checked(Element* e) {
    Group g;
    if (control_type(e) != CTL_RADIO)
        return NULL;
    if (control_checked(e))
        return e;
    if (!group_of(e, &g))
        return NULL;
    for (Node* n = g.root; n; n = node_next(n, g.root))
        if (in_group(n, &g) && control_checked((Element*)n))
            return (Element*)n;
    return NULL;
}

/**
 * Return the next enabled button of the group in tree order, wrapping around; NULL when alone.
 * @param e (Element*)
 * @param forward (bool)
 * @return (Element*)
 */
Element* radio_next(Element* e, bool forward) {
    Group g;
    if (!group_of(e, &g))
        return NULL;
    Element *first = NULL, *last = NULL, *before = NULL;
    bool seen = false;
    for (Node* n = g.root; n; n = node_next(n, g.root)) {
        if (n == &e->n) {
            seen   = true;
            before = last;
            continue;
        }
        if (!in_group(n, &g) || sel_is_disabled((Element*)n))
            continue;
        if (seen && forward)
            return (Element*)n;
        if (!first)
            first = (Element*)n;
        last = (Element*)n;
    }
    return forward ? first : before ? before : last;
}

/**
 * A radio button came into a tree.
 * @param e (Element*)
 * @return (void)
 */
static void radio_came(Element* e) {
    Group g;
    char k[24];
    if (!control_checked(e) || !group_of(e, &g))
        return;
    Control key  = {.group = {g.root, g.form}, .group_name = atom(g.name)};
    Element* was = map_get(&groups, group_key(&key, k));
    if (was && was != e && node_root(&was->n) == g.root && in_group(&was->n, &g))
        put_on(control_of(was), false);
    group_note(e, &g);
}

/**
 * Tell whether a select is drawn as a list box: multiple, or a size above 1.
 * @param s (const Element*)
 * @return (bool)
 */
bool select_is_list(const Element* s) {
    if (el_has(s, A_multiple))
        return true;
    Str v     = str_trim(el_get(s, A_size));
    size_t at = 0;
    int n     = 0;
    lit(v, &at, '+');
    return digits(v, &at, 1, 9, &n) && n > 1;
}

/**
 * Tell whether n is a select or datalist, whose options belong to it alone.
 * @param n (const Node*)
 * @return (bool)
 */
static bool nested(const Node* n) { return el_is(n, T_select) || el_is(n, T_datalist); }

/**
 * Return the option of sel after prev, the first for a NULL prev, or NULL at the end.
 * @param sel (Element*)
 * @param prev (Element*)
 * @return (Element*)
 */
Element* select_next(Element* sel, Element* prev) {
    Node* n   = prev ? &prev->n : &sel->n;
    bool skip = prev != NULL;
    for (;;) {
        n = skip ? node_next_skip(n, &sel->n) : node_next(n, &sel->n);
        if (!n)
            return NULL;
        if (el_is(n, T_option))
            return (Element*)n;
        skip = nested(n);
    }
}

/**
 * Return the select an option belongs to, or NULL.
 * @param o (const Element*)
 * @return (Element*)
 */
Element* option_select(const Element* o) {
    for (Node* n = o->n.parent; n; n = n->parent) {
        if (el_is(n, T_select))
            return (Element*)n;
        if (el_is(n, T_datalist) || el_is(n, T_option))
            return NULL;
    }
    return NULL;
}

/**
 * Tell whether an option is disabled, by itself or by its optgroup.
 * @param o (const Element*)
 * @return (bool)
 */
bool option_disabled(const Element* o) { return sel_is_disabled(o); }

/**
 * Follow a selected attribute that came or went, unless the selectedness is dirty.
 * @param o (Element*)
 * @return (void)
 */
static void sync_option(Element* o) {
    Control* c = control_of(o);
    bool has   = el_has(o, A_selected);
    if (c->on_attr == has)
        return;
    c->on_attr = has;
    if (!c->on_dirty)
        put_on(c, has);
}

/**
 * The selectedness setting algorithm, run late: when somebody looks and the document has changed
 * since.
 * @param s (Element*)
 * @return (Control*)
 */
static Control* sync_select(Element* s) {
    Control* c = control_of(s);
    u64 ver    = s->n.doc->version + 1;
    if (c->synced == ver)
        return c;
    Element *last = NULL, *first = NULL;
    bool multiple = el_has(s, A_multiple);
    u32 sum       = 1;
    for (Element* o = select_next(s, NULL); o; o = select_next(s, o)) {
        sum = sum * 31 + (u32)((uintptr_t)o >> 4);
        sync_option(o);
        if (!first && !option_disabled(o))
            first = o;
        if (!((Control*)o->data)->on)
            continue;
        if (last && !multiple)
            put_on(last->data, false);
        last = o;
    }
    if (sum != c->noptions)
        c->none_ok = false;
    c->noptions = sum;
    if (!last && first && !c->none_ok && !select_is_list(s))
        put_on(first->data, true);
    c->synced = s->n.doc->version + 1;
    return c;
}

/**
 * Return the selectedness of an option after bringing its select up to date.
 * @param o (Element*)
 * @return (bool)
 */
bool option_selected(Element* o) {
    Element* s = option_select(o);
    if (s)
        sync_select(s);
    else
        sync_option(o);
    return ((Control*)o->data)->on;
}

/**
 * Deselect every option of a select except keep, which may be NULL.
 * @param s (Element*)
 * @param keep (Element*)
 * @return (void)
 */
static void only(Element* s, Element* keep) {
    for (Element* o = select_next(s, NULL); o; o = select_next(s, o))
        if (o != keep)
            put_on(control_of(o), false);
}

/**
 * Set the selectedness of an option as script does; a single select drops the others.
 * @param o (Element*)
 * @param on (bool)
 * @return (void)
 */
void option_set_selected(Element* o, bool on) {
    Element* s = option_select(o);
    if (s)
        sync_select(s);
    else
        sync_option(o);
    Control* c  = o->data;
    c->on_dirty = true;
    put_on(c, on);
    if (!s)
        return;
    Control* sc = s->data;
    if (on && !el_has(s, A_multiple))
        only(s, o);
    sc->none_ok = false;
    sc->synced  = 0;
    sync_select(s);
    changed(s);
}

/**
 * Return the index of the first selected option, or -1.
 * @param s (Element*)
 * @return (int)
 */
int select_index(Element* s) {
    sync_select(s);
    int i = 0;
    for (Element* o = select_next(s, NULL); o; o = select_next(s, o), i++)
        if (((Control*)o->data)->on)
            return i;
    return -1;
}

/**
 * Select only the option at index at; an index without an option selects none.
 * @param s (Element*)
 * @param at (int)
 * @return (void)
 */
void select_set_index(Element* s, int at) {
    Control* c   = sync_select(s);
    Element* hit = NULL;
    int i        = 0;
    for (Element* o = select_next(s, NULL); o; o = select_next(s, o))
        if (i++ == at)
            hit = o;
    only(s, hit);
    c->none_ok = !hit;
    if (hit) {
        ((Control*)hit->data)->on_dirty = true;
        put_on(hit->data, true);
    }
    changed(s);
}

/**
 * Guess the MIME type of a file from its extension; "" when unknown.
 * @param name (Str)
 * @return (const char*)
 */
const char* control_type_by_name(Str name) {
    static const struct {
        const char *ext, *type;
    } t[] = {
        {".txt", "text/plain"},
        {".html", "text/html"},
        {".htm", "text/html"},
        {".css", "text/css"},
        {".js", "text/javascript"},
        {".mjs", "text/javascript"},
        {".json", "application/json"},
        {".csv", "text/csv"},
        {".md", "text/markdown"},
        {".xml", "text/xml"},
        {".pdf", "application/pdf"},
        {".zip", "application/zip"},
        {".gz", "application/gzip"},
        {".png", "image/png"},
        {".jpg", "image/jpeg"},
        {".jpeg", "image/jpeg"},
        {".gif", "image/gif"},
        {".webp", "image/webp"},
        {".avif", "image/avif"},
        {".heic", "image/heic"},
        {".svg", "image/svg+xml"},
        {".bmp", "image/bmp"},
        {".ico", "image/x-icon"},
        {".mp3", "audio/mpeg"},
        {".m4a", "audio/mp4"},
        {".wav", "audio/wav"},
        {".ogg", "audio/ogg"},
        {".mp4", "video/mp4"},
        {".mov", "video/quicktime"},
        {".webm", "video/webm"},
        {".woff", "font/woff"},
        {".woff2", "font/woff2"},
        {".ttf", "font/ttf"},
        {".otf", "font/otf"},
        {".wasm", "application/wasm"},
        {".doc", "application/msword"},
        {".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
        {".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
        {".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"}};

    for (size_t i = 0; i < ARRAY_LEN(t); i++) {
        Str x = str_c(t[i].ext);
        if (name.n > x.n && str_ieq(str_sub(name, name.n - x.n, name.n), x))
            return t[i].type;
    }
    return "";
}

/**
 * Choose files by path for a file input; paths that are no readable files are left out.
 * @param e (Element*)
 * @param paths (const Str*)
 * @param n (int)
 * @return (void)
 */
void control_set_files(Element* e, const Str* paths, int n) {
    if (control_type(e) != CTL_FILE)
        return;
    Control* c = control_of(e);
    files_free(c);
    for (int i = 0; i < n; i++) {
        OsStat st;
        char* z = str_dupz(paths[i]);
        if (!os_stat(z, &st) || !os_readable(z) || !st.file) {
            free(z);
            continue;
        }
        size_t at = paths[i].n;
        while (at && z[at - 1] != '/')
            at--;
        Str name = str_c(z + at);
        vec_push(&c->files,
                 (ControlFile){.path  = str_c(z),
                               .name  = {str_dupz(name), name.n},
                               .type  = str_c(str_dupz(str_c(control_type_by_name(name)))),
                               .mtime = floor(st.mtime),
                               .size  = st.size});
        if (!el_has(e, A_multiple))
            break;
    }
    changed(e);
}

/**
 * Choose files for a file input by what is in them.
 * @param e (Element*)
 * @param f (const ControlFile*) copied
 * @param n (int)
 * @return (void)
 */
void control_give_files(Element* e, const ControlFile* f, int n) {
    if (control_type(e) != CTL_FILE)
        return;
    Control* c = control_of(e);
    files_free(c);
    for (int i = 0; i < (el_has(e, A_multiple) ? n : MIN(n, 1)); i++)
        vec_push(&c->files, (ControlFile){.path  = str_c(str_dupz(S(""))),
                                          .name  = {str_dupz(f[i].name), f[i].name.n},
                                          .type  = {str_dupz(f[i].type), f[i].type.n},
                                          .bytes = {str_dupz(f[i].bytes), f[i].bytes.n},
                                          .mtime = floor(f[i].mtime),
                                          .size  = f[i].size});
    changed(e);
}

/**
 * Answer a state pseudo-class for the selector matcher: 1, 0, or -1 when it does not apply.
 * @param ud (void*)
 * @param ce (const Element*)
 * @param q (SelQuery)
 * @return (int)
 */
static int query(void* ud, const Element* ce, SelQuery q) {
    Element* e    = (Element*)(uintptr_t)ce;
    ControlType t = control_type(e);
    UNUSED(ud);
    int r = -1;
    control_quiet++;
    switch (q) {
    case SEL_Q_CHECKED:
        if (t == CTL_CHECKBOX || t == CTL_RADIO)
            r = raw_on(e, A_checked);
        else if (t == CTL_OPTION)
            r = option_select(e) ? option_selected(e) : raw_on(e, A_selected);
        break;
    case SEL_Q_PLACEHOLDER_SHOWN:
        r = control_has_placeholder(t) && el_has(e, A_placeholder) && !control_shown(e).n;
        break;
    case SEL_Q_INDETERMINATE:
    case SEL_Q_DEFAULT:
    case SEL_Q_READ_WRITE:
        break;
    case SEL_Q_USER_VALID:
    case SEL_Q_USER_INVALID: {
        if (t == CTL_NONE || t == CTL_OPTION)
            break;
        const Control* c = e->data;
        const int want   = q == SEL_Q_USER_VALID ? SEL_Q_VALID : SEL_Q_INVALID;
        r = c && c->touched ? (control_hooks.query ? control_hooks.query(e, want) : -1) : 0;
        break;
    }
    default:
        if (control_hooks.query)
            r = control_hooks.query(e, q);
        break;
    }
    control_quiet--;
    return r;
}

/**
 * Store in *out the text :dir() looks at; false when the control has no such text.
 * @param ud (void*)
 * @param ce (const Element*)
 * @param out (Str*)
 * @return (bool)
 */
static bool form_value(void* ud, const Element* ce, Str* out) {
    Element* e = (Element*)(uintptr_t)ce;
    UNUSED(ud);
    ControlType t = control_type(e);
    if (!control_is_text(t) && mode_of(t) != MODE_DEFAULT)
        return false;
    control_quiet++;
    *out = control_is_text(t) ? control_shown(e) : control_value(e);
    control_quiet--;
    return true;
}

/**
 * Tell whether a custom element has the state s, for :state().
 * @param ud (void*)
 * @param e (const Element*)
 * @param s (Atom)
 * @return (bool)
 */
static bool custom_state(void* ud, const Element* e, Atom s) {
    UNUSED(ud);
    return control_hooks.custom_state && control_hooks.custom_state(e, s);
}

/**
 * Return the select whose drop-down shows n, or NULL.
 * @param n (Node*)
 * @return (Element*)
 */
static Element* select_around(Node* n) {
    for (int i = 0; n && i < 64; n = n->parent, i++)
        if (el_is(n, T_select))
            return (Element*)n;
    return NULL;
}

/**
 * DOM observer: settle radio groups for new buttons and report the select around them.
 * @param ud (void*)
 * @param n (Node*)
 * @return (void)
 */
static void ob_inserted(void* ud, Node* n) {
    UNUSED(ud);
    if (is_el(n))
        for (Node* c = n; c; c = node_walk(c, n, false))
            if (el_is(c, T_input) && control_type((Element*)c) == CTL_RADIO &&
                (c->parent || c == n))
                radio_came((Element*)c);
    Element* s = select_around(n);
    if (s)
        changed(s);
}

/**
 * DOM observer: report the select that lost content.
 * @param ud (void*)
 * @param n (Node*)
 * @param parent (Node*)
 * @param prev (Node*)
 * @param next (Node*)
 * @return (void)
 */
static void ob_removed(void* ud, Node* n, Node* parent, Node* prev, Node* next) {
    UNUSED(ud);
    UNUSED(n);
    UNUSED(prev);
    UNUSED(next);
    Element* s = select_around(parent);
    if (s)
        changed(s);
}

/**
 * DOM observer: report the textarea or select whose text changed.
 * @param ud (void*)
 * @param t (Text*)
 * @param off (u32)
 * @param removed (u32)
 * @param added (u32)
 * @param old (Str)
 * @return (void)
 */
static void ob_text(void* ud, Text* t, u32 off, u32 removed, u32 added, Str old) {
    UNUSED(ud);
    UNUSED(off);
    UNUSED(removed);
    UNUSED(added);
    UNUSED(old);
    if (el_is(t->n.parent, T_textarea)) {
        changed((Element*)t->n.parent);
        return;
    }
    Element* s = select_around(t->n.parent);
    if (s)
        changed(s);
}

/**
 * Bring a color input up to date after its alpha or color space has changed.
 * @param e (Element*)
 * @return (void)
 */
static void color_attr_changed(Element* e) {
    Control* c = e->data;
    if (c && c->dirty) {
        Buf b = {0};
        control_sanitize(e, buf_str(&c->text), &b);
        set_text(c, buf_str(&b));
        buf_free(&b);
    }
    changed(e);
}

/**
 * Bring an input up to date with a changed attribute.
 * @param e (Element*)
 * @param n (Atom)
 * @return (void)
 */
static void input_attr_changed(Element* e, Atom n) {
    if (n == A_type && e->data)
        sync_type(e->data);
    if (n == A_checked)
        sync_on(e);
    else if ((n == A_name || n == A_type || n == A_form) && control_type(e) == CTL_RADIO &&
             control_checked(e))
        group_uncheck(e);
    if (n == A_value || n == A_type || n == A_placeholder || n == A_min || n == A_max ||
        n == A_step || n == A_disabled || n == A_multiple)
        changed(e);
    else if (control_type(e) == CTL_COLOR && (n == ATOM("alpha") || n == ATOM("colorspace")))
        color_attr_changed(e);
}

/**
 * DOM observer: bring controls up to date with attributes that affect their state or look.
 * @param ud (void*)
 * @param e (Element*)
 * @param a (const Attr*)
 * @param old (Str)
 * @param had (bool)
 * @return (void)
 */
static void ob_attr(void* ud, Element* e, const Attr* a, Str old, bool had) {
    UNUSED(ud);
    UNUSED(old);
    UNUSED(had);
    Atom n = a->local;
    if (e->ns != NS_HTML || a->ns_uri)
        return;
    if (e->tag == T_input)
        input_attr_changed(e, n);
    else if ((e->tag == T_textarea && n == A_placeholder) ||
             (e->tag == T_select && (n == A_multiple || n == A_size)))
        changed(e);
    else if ((e->tag == T_option || e->tag == T_optgroup) &&
             (n == A_selected || n == A_label || n == A_disabled)) {
        Element* s = select_around(e->n.parent);
        if (s)
            changed(s);
    }
}

static char observer_id;

/**
 * Watch a document for changes that matter to its controls; more calls have no effect.
 * @param d (Document*)
 * @return (void)
 */
void controls_observe(Document* d) {
    static bool installed;
    if (!installed) {
        installed = true;
        sel_set_hooks(
            &(SelHooks){.query = query, .form_value = form_value, .custom_state = custom_state});
    }
    for (size_t i = 0; i < d->observers.n; i++)
        if (d->observers.p[i].ud == &observer_id)
            return;
    doc_observe(d, (DomObserver){.ud           = &observer_id,
                                 .inserted     = ob_inserted,
                                 .removed      = ob_removed,
                                 .attr_changed = ob_attr,
                                 .text_changed = ob_text});
}
