#include "inspect.h"
#include "words.h"
#include <stdlib.h>

enum { LOGS_MAX = 1000, TYPED_MAX = 100, KIDS_MAX = 1000, KEY_MAX = 4000 };

#define TEXT_CUT 4000

/**
 * Free a value with all below it.
 * @param x (IValue*)
 * @return (void)
 */
void inspect_value_free(IValue* x) {
    for (size_t i = 0; i < x->kids.n; i++)
        inspect_value_free(x->kids.p[i]);
    vec_free(&x->kids);
    free(x->name);
    free(x->text);
    free(x->object);
    free(x);
}

/**
 * Append the short form of an object that a RemoteObject has: {a: 1, b: "x"} or [1, 2].
 * @param j (const Json*) an ObjectPreview
 * @param b (Buf*)
 * @return (bool) false when there is none
 */
static bool put_preview(const Json* j, Buf* b) {
    const Json* l = json_get(j, "properties");
    bool list     = str_eq(json_text(j, "subtype"), S("array"));
    Str of        = json_text(j, "description");
    if (!l || str_eq(json_text(j, "subtype"), S("error")))
        return false;
    if (!str_ieq(of, json_text(j, "type")))
        buf_printf(b, STR_FMT " ", STR_ARG(of));
    buf_putc(b, list ? '[' : '{');
    for (const Json* e = l->child; e; e = e->next) {
        Str s = json_text(e, "value");
        if (e != l->child)
            buf_puts(b, S(", "));
        if (!list)
            buf_printf(b, STR_FMT ": ", STR_ARG(json_text(e, "name")));
        if (str_eq(json_text(e, "type"), S("string")))
            buf_printf(b, "\"" STR_FMT "\"", STR_ARG(s));
        else
            buf_puts(b, s.n ? s : json_text(e, "type"));
    }
    if (json_true(j, "overflow"))
        buf_puts(b, S(", \xE2\x80\xA6"));
    buf_putc(b, list ? ']' : '}');
    return true;
}

/**
 * Make a value of a RemoteObject.
 * @param j (const Json*)
 * @param name (Str) empty: it has none
 * @param plain (bool) a string is shown without quotes
 * @return (IValue*)
 */
IValue* inspect_value(const Json* j, Str name, bool plain) {
    IValue* x     = xcalloc(1, sizeof *x);
    Str type      = json_text(j, "type");
    const Json* k = json_get(j, "value");
    Buf b         = {0};
    x->name       = name.n ? str_dupz(name) : NULL;
    x->object     = inspect_copy(j, "objectId");
    x->tone       = plain ? INK_TEXT : INK_VALUE;
    if (str_eq(type, S("string")))
        buf_printf(&b, plain ? STR_FMT : "\"" STR_FMT "\"", STR_ARG(k ? k->text : S("")));
    else if (x->object && put_preview(json_get(j, "preview"), &b))
        x->tone = INK_TEXT;
    else if (json_text(j, "description").n)
        buf_puts(&b, json_text(j, "description"));
    else if (json_text(j, "unserializableValue").n)
        buf_puts(&b, json_text(j, "unserializableValue"));
    else if (k)
        buf_puts(&b, k->raw);
    else
        buf_puts(&b, type);
    if (str_eq(json_text(j, "subtype"), S("error")))
        x->tone = INK_BAD;
    if (!x->object && (str_eq(type, S("undefined")) || str_eq(json_text(j, "subtype"), S("null"))))
        x->tone = INK_DIM;
    b.n     = MIN(b.n, (size_t)TEXT_CUT * 16);
    x->text = str_dupz(buf_str(&b));
    buf_free(&b);
    return x;
}

/**
 * Open or shut a value.
 * @param v (Inspect*)
 * @param x (IValue*)
 * @return (void)
 */
void inspect_open_value(Inspect* v, IValue* x) {
    v->stale = true;
    x->open  = !x->open;
    if (x->open)
        inspect_read_value(v, x);
}

/**
 * Ask for what is inside a value that is open.
 * @param v (Inspect*)
 * @param x (IValue*)
 * @return (void)
 */
void inspect_read_value(Inspect* v, IValue* x) {
    if (x->asked || !x->object)
        return;
    const Json* r =
        inspect_want(v, "Runtime.getProperties",
                     "{'objectId':%z,'ownProperties':true,'generatePreview':true}", x->object);
    x->asked        = r != NULL;
    x->waits        = !r && v->late;
    const Json *own = json_get(r, "result"), *inner = json_get(r, "internalProperties");
    for (const Json* e = own ? own->child : NULL; e && x->kids.n < KIDS_MAX; e = e->next)
        if (json_get(e, "value"))
            vec_push(&x->kids, inspect_value(json_get(e, "value"), json_text(e, "name"), false));
        else {
            IValue* k = inspect_value(json_get(e, "get"), json_text(e, "name"), false);
            k->tone   = INK_DIM;
            set_z(&k->text, S("(getter)"));
            vec_push(&x->kids, k);
        }
    for (const Json* e = inner ? inner->child : NULL; e && x->kids.n < KIDS_MAX; e = e->next)
        if (json_get(e, "value"))
            vec_push(&x->kids, inspect_value(json_get(e, "value"), json_text(e, "name"), false));
}

/**
 * Free a line of the console.
 * @param l (ILog*)
 * @return (void)
 */
static void log_free(ILog* l) {
    for (size_t i = 0; i < l->parts.n; i++)
        inspect_value_free(l->parts.p[i]);
    vec_free(&l->parts);
    free(l->where);
    free(l->key);
    free(l);
}

/**
 * Add a line to the console, the oldest of too many goes.
 * @param v (Inspect*)
 * @param tone (Ink)
 * @param mark (char)
 * @return (ILog*)
 */
static ILog* log_add(Inspect* v, Ink tone, char mark) {
    ILog* l = xcalloc(1, sizeof *l);
    *l      = (ILog){.tone = (u8)tone, .mark = mark, .count = 1};
    if (v->logs.n >= LOGS_MAX) {
        log_free(v->logs.p[0]);
        vec_remove(&v->logs, 0);
    }
    vec_push(&v->logs, l);
    v->errors += tone == INK_BAD && !mark;
    v->stale = true;
    return l;
}

/**
 * Add a text to a line of the console.
 * @param l (ILog*)
 * @param s (Str)
 * @param tone (Ink)
 * @return (void)
 */
static void log_text(ILog* l, Str s, Ink tone) {
    IValue* x = xcalloc(1, sizeof *x);
    *x        = (IValue){.text = str_dupz(s), .tone = (u8)tone};
    vec_push(&l->parts, x);
}

/**
 * Write a place in a script short: "app.js:12".
 * @param url (Str)
 * @param line (int) from 0
 * @return (char*) or NULL when it has no address
 */
static char* place(Str url, int line) {
    size_t from = 0, n = url.n;
    for (size_t i = 0; i < n; i++)
        if (url.p[i] == '?' || url.p[i] == '#')
            n = i;
    for (size_t i = 0; i + 1 < n; i++)
        if (url.p[i] == '/')
            from = i + 1;
    if (!n)
        return NULL;
    Buf b = {0};
    buf_printf(&b, STR_FMT ":%d", (int)MIN(n - from, 60), url.p + from, line + 1);
    char* z = str_dupz(buf_str(&b));
    buf_free(&b);
    return z;
}

/**
 * Count a message that says the same as the last one instead of adding it.
 * @param v (Inspect*)
 * @param key (Str)
 * @return (bool)
 */
static bool repeats(Inspect* v, Str key) {
    ILog* l = v->logs.n ? vec_last(&v->logs) : NULL;
    if (!l || !l->key || !str_eq(key, str_c(l->key)))
        return false;
    l->count++;
    v->stale = true;
    return true;
}

/**
 * InspectPanel.clear.
 * @param v (Inspect*)
 * @return (void)
 */
static void log_clear(Inspect* v) {
    while (v->logs.n)
        log_free(vec_pop(&v->logs));
    v->errors = 0;
    v->stale  = true;
}

/**
 * The page has written to the console.
 * @param v (Inspect*)
 * @param p (const Json*)
 * @return (void)
 */
static void on_console(Inspect* v, const Json* p) {
    Str kind      = json_text(p, "type");
    const Json* a = json_get(p, "args");
    const Json* s = json_get(json_get(p, "stackTrace"), "callFrames");
    Ink tone      = str_eq(kind, S("error")) || str_eq(kind, S("assert")) ? INK_BAD
                    : str_eq(kind, S("warning"))                          ? INK_WARN
                    : str_eq(kind, S("debug"))                            ? INK_DIM
                                                                          : INK_TEXT;
    if (str_eq(kind, S("endGroup")))
        return;
    if (str_eq(kind, S("clear"))) {
        log_clear(v);
        return;
    }
    const Json* at = s ? s->child : NULL;
    char* where    = at ? place(json_text(at, "url"), (int)json_num(at, "lineNumber", 0)) : NULL;
    bool simple    = a && a->child;
    Buf key        = {0};
    buf_printf(&key, STR_FMT "|%s", STR_ARG(kind), where ? where : "");
    for (const Json* e = a ? a->child : NULL; e; e = e->next) {
        simple &= !json_text(e, "objectId").n;
        buf_putc(&key, '|');
        buf_puts(&key, str_sub(e->raw, 0, KEY_MAX));
    }
    simple &= key.n <= KEY_MAX;
    if (simple && repeats(v, buf_str(&key)))
        free(where);
    else {
        ILog* l  = log_add(v, tone, 0);
        l->where = where;
        l->key   = simple ? str_dupz(buf_str(&key)) : NULL;
        if (str_eq(kind, S("assert")))
            log_text(l, tr_text(S("Assertion failed")), INK_BAD);
        for (const Json* e = a ? a->child : NULL; e; e = e->next)
            vec_push(&l->parts, inspect_value(e, S(""), true));
    }
    buf_free(&key);
}

/**
 * Add what was thrown to a line of the console.
 * @param l (ILog*)
 * @param d (const Json*) ExceptionDetails
 * @return (void)
 */
static void log_thrown(ILog* l, const Json* d) {
    const Json* e = json_get(d, "exception");
    if (e) {
        IValue* x = inspect_value(e, S(""), true);
        x->tone   = INK_BAD;
        vec_push(&l->parts, x);
    } else
        log_text(l, json_text(d, "text"), INK_BAD);
}

/**
 * Fill the line of the console that says what a typed line gave.
 * @param l (ILog*)
 * @param r (const Json*) the result of the call, NULL when it failed
 * @return (void)
 */
static void log_answer(ILog* l, const Json* r) {
    const Json* thrown = json_get(r, "exceptionDetails");
    l->tone            = !r || thrown ? INK_BAD : INK_TEXT;
    if (!r)
        log_text(l, tr_text(S("The page is busy or gone")), INK_BAD);
    else if (thrown)
        log_thrown(l, thrown);
    else
        vec_push(&l->parts, inspect_value(json_get(r, "result"), S(""), false));
}

/**
 * The answer to a call has come after all: put it on the line that waits for it.
 * @param v (Inspect*)
 * @param id (int) of the call
 * @param r (const Json*) its result, NULL when it failed
 * @return (void)
 */
void inspect_late(Inspect* v, int id, const Json* r) {
    for (size_t i = 0; i < v->logs.n; i++) {
        ILog* l = v->logs.p[i];
        if (l->late != id)
            continue;
        for (size_t k = 0; k < l->parts.n; k++)
            inspect_value_free(l->parts.p[k]);
        l->parts.n = 0;
        l->late    = 0;
        log_answer(l, r);
        v->stale = true;
        return;
    }
}

/**
 * An error was not caught.
 * @param v (Inspect*)
 * @param d (const Json*) ExceptionDetails
 * @param mark (char) '<': by what was typed
 * @return (void)
 */
static void log_error(Inspect* v, const Json* d, char mark) {
    ILog* l  = log_add(v, INK_BAD, mark);
    l->where = mark ? NULL : place(json_text(d, "url"), (int)json_num(d, "lineNumber", 0));
    log_thrown(l, d);
}

static bool g_pastes;

/**
 * Tell whether a text may be pasted into the console.
 * @param v (Inspect*)
 * @return (bool)
 */
bool inspect_may_paste(Inspect* v) {
    if (!g_pastes) {
        inspect_log(
            v,
            tr_text(S("What you paste here can take over your accounts. If somebody told you "
                      "to do it, do not.")),
            INK_BAD);
        inspect_log(v, tr_text(S("To paste anyway, first type: allow pasting")), INK_WARN);
        v->left.ended = true;
    }
    return g_pastes;
}

/**
 * Run what was typed, in the function that is chosen if a script stands still.
 * @param v (Inspect*)
 * @param line (Str)
 * @return (void)
 */
void inspect_run(Inspect* v, Str line) {
    const Json* r;
    if (!str_trim(line).n)
        return;
    log_text(log_add(v, INK_TEXT, '>'), line, INK_TEXT);
    vec_push(&v->typed, str_dupz(line));
    if (v->typed.n > TYPED_MAX) {
        free(v->typed.p[0]);
        vec_remove(&v->typed, 0);
    }
    v->recall     = 0;
    v->left.ended = true;
    if (str_eq(str_trim(line), str_c(dev_paste_word))) {
        g_pastes = true;
        return;
    }
    if (v->frames.n)
        r = inspect_ask(v, "Debugger.evaluateOnCallFrame",
                        "{'callFrameId':%z,'expression':%s,'generatePreview':true,'replMode':true}",
                        v->frames.p[v->frame]->id, line);
    else
        r = inspect_ask(v, "Runtime.evaluate",
                        "{'expression':%s,'includeCommandLineAPI':true,'generatePreview':true,"
                        "'userGesture':true,'replMode':true}",
                        line);
    const int late = r ? 0 : v->late;
    ILog* l        = log_add(v, INK_TEXT, '<');
    if (late) {
        l->late = late;
        log_text(l, S("\xe2\x80\xa6"), INK_DIM);
    } else
        log_answer(l, r);
}

/**
 * Append a value and what is open below it.
 * @param v (Inspect*)
 * @param l (IList*)
 * @param x (IValue*)
 * @param depth (int)
 * @return (void)
 */
void irow_value(Inspect* v, IList* l, IValue* x, int depth) {
    IRow* r = irow_add(l, IR_VALUE, x, depth);
    if (x->waits && x->open)
        inspect_read_value(v, x);
    if (x->object)
        r->fold = x->open;
    if (x->name) {
        irow_text(r, str_c(x->name), INK_NAME);
        if (*x->text)
            irow_text(r, S(": "), INK_DIM);
    }
    irow_text(r, itext_line(&v->rows, str_c(x->text)), x->tone);
    if (x->open)
        for (size_t i = 0; i < x->kids.n && depth < 60; i++)
            irow_value(v, l, x->kids.p[i], depth + 1);
}

/**
 * Append a text of the console, wrapped, on as many lines as it takes.
 * @param v (Inspect*)
 * @param g (const ILog*)
 * @param s (Str)
 * @param width (f32)
 * @return (void)
 */
static void log_lines(Inspect* v, const ILog* g, Str s, f32 width) {
    enum { LINES_MAX = 200 };

    const f32 one   = ui_text_w(S("0000000000"), T_CODE) / 10;
    const size_t in = (size_t)MAX(20, width / MAX(1, one));
    int lines       = 0;
    do {
        ptrdiff_t nl = str_find_ch(s, '\n');
        Str line     = nl < 0 ? s : str_sub(s, 0, (size_t)nl);
        Str part     = str_cut(line, in);
        if (part.n < line.n) {
            size_t gap = part.n;
            while (gap > part.n / 2 && part.p[gap - 1] != ' ')
                gap--;
            part = gap > part.n / 2 ? str_sub(part, 0, gap) : part;
        }
        IRow* r = irow_add(&v->left, IR_NOTE, NULL, 0);
        r->tone = g->tone == INK_BAD || g->tone == INK_WARN ? g->tone : INK_TEXT;
        irow_text(r, part, g->tone == INK_BAD ? INK_BAD : g->mark == '>' ? INK_NAME : g->tone);
        s = part.n < line.n ? str_sub(s, part.n, s.n)
            : nl < 0        ? S("")
                            : str_sub(s, (size_t)nl + 1, s.n);
    } while (s.n && ++lines < LINES_MAX);
}

/**
 * Make the lines of the console, those that the filter fits.
 * @param v (Inspect*)
 * @return (void)
 */
static void console_rows(Inspect* v) {
    const f32 width = v->left.r.w;
    Str want        = buf_str(&v->filter.text);
    for (size_t i = 0; i < v->logs.n; i++) {
        ILog* g           = v->logs.p[i];
        const size_t from = v->left.rows.n;
        Buf b             = {0};
        bool opens        = false;
        for (size_t k = 0; k < g->parts.n; k++) {
            opens |= g->parts.p[k]->object != NULL;
            buf_printf(&b, "%s%s", k ? " " : "", g->parts.p[k]->text);
        }
        if (!itext_has(buf_str(&b), want)) {
            buf_free(&b);
            continue;
        }
        if (g->parts.n == 1 && opens && g->tone != INK_BAD)
            irow_value(v, &v->left, g->parts.p[0], 0);
        else {
            log_lines(v, g, arena_str(&v->rows, buf_str(&b)), width - 190);
            for (size_t k = 0; k < g->parts.n && g->parts.n > 1; k++)
                if (g->parts.p[k]->object)
                    irow_value(v, &v->left, g->parts.p[k], 1);
        }
        buf_free(&b);
        if (from >= v->left.rows.n)
            continue;
        IRow* first = &v->left.rows.p[from];
        first->mark = g->mark;
        first->top  = true;
        if (g->count > 1)
            first->end =
                arena_printf(&v->rows, "%d\xC3\x97  %s", g->count, g->where ? g->where : "");
        else if (g->where)
            first->end = str_c(g->where);
    }
    if (!v->left.rows.n)
        irow_note(&v->left,
                  want.n ? "Nothing here has this in it"
                         : "What the page writes appears here from now on",
                  INK_DIM);
}

/**
 * Bring back a line that was typed before.
 * @param v (Inspect*)
 * @param by (int) 1: an older one
 * @return (void)
 */
static void recall(Inspect* v, int by) {
    v->recall = CLAMP(v->recall + by, 0, (int)v->typed.n);
    field_set(&v->line, v->recall ? str_c(v->typed.p[v->typed.n - (size_t)v->recall]) : S(""),
              false);
}

/**
 * Add a line of the browser's own to the console.
 * @param v (Inspect*)
 * @param text (Str)
 * @param tone (Ink)
 * @return (void)
 */
void inspect_log(Inspect* v, Str text, Ink tone) { log_text(log_add(v, tone, 0), text, tone); }

/**
 * InspectPanel.event.
 * @param v (Inspect*)
 * @param method (Str)
 * @param p (const Json*)
 * @return (void)
 */
static void on_event(Inspect* v, Str method, const Json* p) {
    if (str_eq(method, S("Runtime.consoleAPICalled")))
        on_console(v, p);
    else if (str_eq(method, S("Runtime.exceptionThrown")))
        log_error(v, json_get(p, "exceptionDetails"), 0);
    else if (str_eq(method, S("Log.entryAdded"))) {
        const Json* e = json_get(p, "entry");
        ILog* l  = log_add(v, str_eq(json_text(e, "level"), S("error")) ? INK_BAD : INK_WARN, 0);
        l->where = place(json_text(e, "url"), (int)json_num(e, "lineNumber", 0));
        log_text(l, json_text(e, "text"), l->tone);
    }
}

/**
 * InspectPanel.edit: the arrows bring back what was typed before.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool line_edit(Win* w, Inspect* v, Str cmd) {
    UNUSED(w);
    const int by = str_eq(cmd, S("moveUp")) ? 1 : str_eq(cmd, S("moveDown")) ? -1 : 0;
    if (by)
        recall(v, by);
    return by != 0;
}

/**
 * InspectPanel.place: all of it is one list.
 * @param v (Inspect*)
 * @param r (Rect)
 * @return (void)
 */
static void place_list(Inspect* v, Rect r) { v->left.r = r; }

/**
 * InspectPanel.end.
 * @param v (Inspect*)
 * @return (void)
 */
static void end(Inspect* v) {
    log_clear(v);
    for (size_t i = 0; i < v->typed.n; i++)
        free(v->typed.p[i]);
    vec_free(&v->typed);
    vec_free(&v->logs);
}

const InspectPanel inspect_console = {.name  = "Console",
                                      .find  = "Filter",
                                      .clear = log_clear,
                                      .place = place_list,
                                      .rows  = console_rows,
                                      .edit  = line_edit,
                                      .line  = inspect_run,
                                      .event = on_event,
                                      .anew  = log_clear,
                                      .end   = end};
