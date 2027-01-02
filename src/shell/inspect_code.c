#include "inspect.h"
#include "kit.h"
#include "words.h"
#include <stdio.h>
#include <stdlib.h>

#define GUTTER 52.f

enum { SCRIPTS_MAX = 4000, FOUND_MAX = 2000, FOUND_LONG = 300, WATCH_MAX = 100 };

typedef enum { RESUME = 1, OVER, INTO, OUT, THROWS, NICE, FILES, SEARCH } ICodeAct;

typedef enum { WATCH_NEW = 1, WATCHED, BREAK_ROW, FOUND_ROW } ICodeRow;

/**
 * Free a script.
 * @param s (IScript*)
 * @return (void)
 */
static void script_free(IScript* s) {
    free(s->id);
    free(s->url);
    free(s->text);
    free(s->map);
    imap_free(s->maps);
    itext_free(&s->plain);
    itext_free(&s->nice);
    free(s);
}

/**
 * Find a script by its number, or a style sheet by "css" and its.
 * @param v (Inspect*)
 * @param id (Str)
 * @return (IScript*) or NULL
 */
IScript* inspect_script(Inspect* v, Str id) {
    for (size_t i = v->scripts.n; id.n && i-- > 0;)
        if (str_eq(id, str_c(v->scripts.p[i]->id)))
            return v->scripts.p[i];
    return NULL;
}

/**
 * Forget what was found in all files.
 * @param v (Inspect*)
 * @return (void)
 */
static void found_drop(Inspect* v) {
    while (v->found.n)
        free(vec_pop(&v->found).text);
    vec_free(&v->found);
    set_z(&v->found_for, S(""));
}

/**
 * Forget the functions of the script that stood still.
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_drop_frames(Inspect* v) {
    for (size_t i = 0; i < v->frames.n; i++) {
        IFrame* f = v->frames.p[i];
        for (size_t k = 0; k < f->scopes.n; k++)
            inspect_value_free(f->scopes.p[k]);
        vec_free(&f->scopes);
        free(f->id);
        free(f->name);
        free(f->script);
        free(f);
    }
    v->frames.n = 0;
    v->frame    = 0;
    v->stale = v->rewatch = true;
}

/**
 * Forget the scripts: the tab shows another document.
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_drop_scripts(Inspect* v) {
    iload_drop(v);
    found_drop(v);
    while (v->scripts.n)
        script_free(vec_pop(&v->scripts));
    v->script = NULL;
    inspect_drop_frames(v);
}

/**
 * Return the text of a file as it is shown.
 * @param s (const IScript*)
 * @return (const IText*)
 */
static const IText* shown_text(const IScript* s) { return s->shows_nice ? &s->nice : &s->plain; }

/**
 * Return the place in its file of a line that is shown.
 * @param s (const IScript*)
 * @param i (int)
 * @return (IPlace)
 */
static IPlace place_of(const IScript* s, int i) {
    IPlace p = itext_place(shown_text(s), i);
    p.line += s->first;
    return p;
}

/**
 * Return the line that shows a place of a file.
 * @param s (const IScript*)
 * @param p (IPlace)
 * @return (int)
 */
static int line_with(const IScript* s, IPlace p) {
    p.line -= s->first;
    return itext_line_of(shown_text(s), p);
}

/**
 * Get the text of a file.
 * @param v (Inspect*)
 * @param s (IScript*)
 * @return (void)
 */
static void read_text(Inspect* v, IScript* s) {
    if (s->text)
        return;
    const Json* r = s->sheet
                        ? inspect_want(v, "CSS.getStyleSheetText", "{'styleSheetId':%z}", s->id + 3)
                        : inspect_want(v, "Debugger.getScriptSource", "{'scriptId':%z}", s->id);
    s->waits      = !r && v->late;
    if (!r)
        return;
    s->text = str_dupz(json_text(r, s->sheet ? "text" : "scriptSource"));
    itext_free(&s->plain);
    itext_plain(&s->plain, str_c(s->text));
}

/**
 * Show a file, with a line in the middle.
 * @param v (Inspect*)
 * @param s (IScript*)
 * @param p (IPlace) in the file; line -1: its beginning
 * @return (void)
 */
static void show(Inspect* v, IScript* s, IPlace p) {
    v->script = s;
    v->stale  = true;
    if (!s)
        return;
    read_text(v, s);
    const int last = MAX(0, itext_count(shown_text(s)) - 1),
              line = p.line < 0 ? 0 : CLAMP(line_with(s, p), 0, last);
    v->code_line   = line;
    v->code_x      = 0;
    v->code_y      = p.line < 0 ? 0 : MAX(0, (f32)line * CODE_ROW - v->code.h * .4f);
}

/**
 * Show a script, with a line in the middle.
 * @param v (Inspect*)
 * @param s (IScript*)
 * @param line (int) from 0 in its file, or -1
 * @return (void)
 */
void inspect_show_script(Inspect* v, IScript* s, int line) { show(v, s, (IPlace){line, 0}); }

/**
 * Go to a place in a file.
 * @param v (Inspect*)
 * @param id (Str) of a script or a sheet
 * @param line (int)
 * @return (void)
 */
void inspect_show_place(Inspect* v, Str id, int line) {
    IScript* s = inspect_script(v, id);
    if (!s)
        return;
    inspect_pane(v, INSPECT_SOURCES);
    show(v, s, (IPlace){line, 0});
}

/**
 * Find the file that a place of a script was written in.
 * @param v (Inspect*)
 * @param s (IScript**) becomes that file, if there is one
 * @param p (IPlace*)
 * @return (void)
 */
static void to_origin(Inspect* v, IScript** s, IPlace* p) {
    int file;
    IPlace at;
    if (!*s || !(*s)->maps ||
        !imap_to((*s)->maps, (IPlace){p->line - (*s)->first, p->col}, &file, &at))
        return;
    for (size_t i = 0; i < v->scripts.n; i++)
        if (v->scripts.p[i]->of == *s && v->scripts.p[i]->file == file) {
            *s = v->scripts.p[i];
            *p = at;
            return;
        }
}

/**
 * Show the function that is chosen of a script that stands still.
 * @param v (Inspect*)
 * @return (void)
 */
static void show_frame(Inspect* v) {
    const IFrame* f = v->frames.p[v->frame];
    IScript* s      = inspect_script(v, str_c(f->script));
    IPlace p        = {f->line, f->col};
    to_origin(v, &s, &p);
    show(v, s, p);
    v->rewatch = true;
}

/**
 * Add a file to the list.
 * @param v (Inspect*)
 * @param s (IScript)
 * @return (IScript*) NULL: there are too many
 */
static IScript* add_file(Inspect* v, IScript s) {
    IScript* made = xcalloc(1, sizeof *made);
    *made         = s;
    if (v->scripts.n < SCRIPTS_MAX && *made->url) {
        vec_push(&v->scripts, made);
        return made;
    }
    script_free(made);
    return NULL;
}

/**
 * Take a source map that has come: the files it names join the list.
 * @param v (Inspect*)
 * @param s (IScript*) the script it is of
 * @param json (Str)
 * @return (void)
 */
void inspect_map_came(Inspect* v, IScript* s, Str json) {
    IMap* m  = imap_parse(json);
    s->asked = 2;
    v->stale = true;
    if (!m) {
        inspect_log(v, tr_text(S("A source map could not be read")), INK_DIM);
        return;
    }
    s->maps = m;
    for (int i = 0; i < imap_files(m); i++) {
        const Str text = imap_text(m, i);
        if (!text.n)
            continue;
        IScript* f = add_file(v, (IScript){.id   = str_dupz(S("")),
                                           .url  = str_dupz(imap_name(m, i)),
                                           .text = str_dupz(text),
                                           .of   = s,
                                           .file = i});
        if (!f)
            break;
        itext_plain(&f->plain, text);
    }
    if (v->frames.n && !strcmp(v->frames.p[v->frame]->script, s->id))
        show_frame(v);
}

/**
 * Return where a line that is shown is in a script: one that a script was made of has none itself.
 * @param s (const IScript*) becomes the script
 * @param i (int)
 * @param out (IPlace*)
 * @return (const IScript*) the script; NULL: nothing there became code
 */
static const IScript* code_at(const IScript* s, int i, IPlace* out) {
    *out = place_of(s, i);
    if (!s->of)
        return s->sheet ? NULL : s;
    if (!imap_from(s->of->maps, s->file, out->line, out))
        return NULL;
    out->line += s->of->first;
    return s->of;
}

/**
 * Find the breakpoint on a line that is shown.
 * @param v (Inspect*)
 * @param s (const IScript*)
 * @param i (int)
 * @return (IBreak*) or NULL
 */
static IBreak* break_on(Inspect* v, const IScript* s, int i) {
    for (size_t k = 0; k < v->breaks.n; k++) {
        IBreak* b = &v->breaks.p[k];
        if (b->file ? s->of && b->line == place_of(s, i).line && !strcmp(b->file, s->url)
                    : !s->of && !s->sheet && !strcmp(b->url, s->url) && b->at.line >= s->first &&
                          line_with(s, b->at) == i)
            return b;
    }
    return NULL;
}

/**
 * Take a breakpoint away.
 * @param v (Inspect*)
 * @param b (IBreak*)
 * @return (void)
 */
static void break_drop(Inspect* v, IBreak* b) {
    if (b->id)
        inspect_ask(v, "Debugger.removeBreakpoint", "{'breakpointId':%z}", b->id);
    free(b->id);
    free(b->url);
    free(b->when);
    free(b->file);
    vec_remove(&v->breaks, (size_t)(b - v->breaks.p));
    v->stale = true;
}

/**
 * Set a breakpoint in the page as it is noted here.
 * @param v (Inspect*)
 * @param b (IBreak*) its place becomes the one it got
 * @return (bool) false: nothing can stop there
 */
static bool break_arm(Inspect* v, IBreak* b) {
    const Json* r =
        inspect_ask(v, "Debugger.setBreakpointByUrl",
                    "{'url':%z,'lineNumber':%d,'columnNumber':%d,'condition':%z,'log':%b}", b->url,
                    b->at.line, b->at.col, b->when ? b->when : "", b->log);
    const Json* l = json_get(r, "locations");
    if (!r)
        return false;
    b->id = inspect_copy(r, "breakpointId");
    if (!l || !l->child)
        return false;
    b->at = (IPlace){inspect_int(l->child, "lineNumber", b->at.line),
                     inspect_int(l->child, "columnNumber", 0)};
    return true;
}

/**
 * Set a breakpoint on a line of the file on show, in place of one that is there.
 * @param v (Inspect*)
 * @param i (int) the line that is shown
 * @param when (Str) a condition, or what is to be written; empty: always
 * @param log (bool) it writes, and does not stop
 * @return (void)
 */
static void set_break(Inspect* v, int i, Str when, bool log) {
    IPlace p;
    const IScript* s = v->script ? code_at(v->script, i, &p) : NULL;
    IBreak* old      = s ? break_on(v, v->script, i) : NULL;
    if (!s || !*s->url)
        return;
    if (old)
        break_drop(v, old);
    IBreak b = {.url  = str_dupz(str_c(s->url)),
                .at   = p,
                .when = when.n ? str_dupz(when) : NULL,
                .log  = log,
                .file = v->script->of ? str_dupz(str_c(v->script->url)) : NULL,
                .line = place_of(v->script, i).line};
    vec_push(&v->breaks, b);
    IBreak* made = &vec_last(&v->breaks);
    if (!break_arm(v, made)) {
        break_drop(v, made);
        return;
    }
    for (size_t k = 0; k + 1 < v->breaks.n; k++)
        if (!strcmp(v->breaks.p[k].url, made->url) && v->breaks.p[k].at.line == made->at.line &&
            v->breaks.p[k].at.col == made->at.col) {
            break_drop(v, &v->breaks.p[k]);
            break;
        }
    v->stale = true;
}

/**
 * Set a breakpoint on a line, or take the one there away.
 * @param v (Inspect*)
 * @param i (int)
 * @return (void)
 */
static void flip_break(Inspect* v, int i) {
    IBreak* b = v->script ? break_on(v, v->script, i) : NULL;
    if (b)
        break_drop(v, b);
    else
        set_break(v, i, S(""), false);
}

/**
 * Switch a breakpoint off, or on again.
 * @param v (Inspect*)
 * @param b (IBreak*)
 * @return (void)
 */
static void switch_break(Inspect* v, IBreak* b) {
    b->off = !b->off;
    if (b->off) {
        inspect_ask(v, "Debugger.removeBreakpoint", "{'breakpointId':%z}", b->id);
        free(b->id);
        b->id = NULL;
    } else
        break_arm(v, b);
    v->stale = true;
}

/**
 * Offer what can be done with a line.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param x (f32)
 * @param y (f32)
 * @return (void)
 */
static void line_menu(Win* w, Inspect* v, f32 x, f32 y) {
    enum { STOP = 1, WHEN, LOG, NONE };

    if (!v->script || v->script->sheet || !in(v->code, x, y))
        return;
    const IBreak* b = break_on(v, v->script, v->code_line);
    MenuItem l[]    = {
        {.title = "Stop Here", .id = STOP, .checked = b && !b->when},
        {.title = "Stop Here If\xE2\x80\xA6", .id = WHEN, .checked = b && b->when && !b->log},
        {.title = "Write to the Console\xE2\x80\xA6", .id = LOG, .checked = b && b->log},
        {0},
        {.title = "Do Not Stop Here", .id = NONE, .disabled = !b}};
    char* const had = str_dupz(str_c(b ? b->when : NULL));
    const int line = v->code_line, what = plat_menu(w, inspect_x(w, x), y, l, ARRAY_LEN(l));
    if (inspect_of(w) == v && what) {
        v->asked_line = line;
        if (what == STOP)
            set_break(v, line, S(""), false);
        else if (what == NONE)
            flip_break(v, line);
        else
            inspect_edit_text(w, v, what == WHEN ? "when" : "log", str_c(had), false);
    }
    free(had);
}

/**
 * A script stands still: note where, and what its functions know.
 * @param v (Inspect*)
 * @param p (const Json*)
 * @return (void)
 */
static void on_paused(Inspect* v, const Json* p) {
    const Json* l = json_get(p, "callFrames");
    inspect_drop_frames(v);
    set_z(&v->why, json_text(p, "reason"));
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        const Json *at = json_get(e, "location"), *scopes = json_get(e, "scopeChain");
        IFrame* f = xcalloc(1, sizeof *f);
        *f        = (IFrame){.id     = str_dupz(json_text(e, "callFrameId")),
                             .name   = str_dupz(json_text(e, "functionName")),
                             .script = str_dupz(json_text(at, "scriptId")),
                             .line   = inspect_int(at, "lineNumber", 0),
                             .col    = inspect_int(at, "columnNumber", 0)};
        for (const Json* k = scopes ? scopes->child : NULL; k; k = k->next) {
            IValue* x = inspect_value(json_get(k, "object"), json_text(k, "type"), false);
            set_z(&x->text, S(""));
            vec_push(&f->scopes, x);
        }
        vec_push(&v->frames, f);
    }
    v->arrived = true;
}

/**
 * Forget the text of a style sheet that has changed, or all of one that has gone.
 * @param v (Inspect*)
 * @param id (Str)
 * @param gone (bool)
 * @return (void)
 */
static void sheet_changed(Inspect* v, Str id, bool gone) {
    char z[24];
    snprintf(z, sizeof z, "css" STR_FMT, STR_ARG(str_cut(id, 16)));
    IScript* s = inspect_script(v, str_c(z));
    if (!s)
        return;
    itext_free(&s->plain);
    itext_free(&s->nice);
    s->shows_nice = false;
    free(s->text);
    s->text = NULL;
    if (!gone)
        return;
    v->script = v->script == s ? NULL : v->script;
    found_drop(v);
    for (size_t i = 0; i < v->scripts.n; i++)
        if (v->scripts.p[i] == s) {
            vec_remove(&v->scripts, i);
            script_free(s);
            return;
        }
}

/**
 * InspectPanel.event.
 * @param v (Inspect*)
 * @param method (Str)
 * @param p (const Json*)
 * @return (void)
 */
static void on_event(Inspect* v, Str method, const Json* p) {
    if (str_eq(method, S("Debugger.scriptParsed"))) {
        const Str map = json_text(p, "sourceMapURL");
        add_file(v, (IScript){.id    = str_dupz(json_text(p, "scriptId")),
                              .url   = str_dupz(json_text(p, "url")),
                              .map   = map.n ? str_dupz(map) : NULL,
                              .first = inspect_int(p, "startLine", 0)});
    } else if (str_eq(method, S("CSS.styleSheetAdded"))) {
        const Json* h = json_get(p, "header");
        Buf id        = {0};
        buf_printf(&id, "css" STR_FMT, STR_ARG(json_text(h, "styleSheetId")));
        if (!inspect_script(v, buf_str(&id)))
            add_file(v, (IScript){.id     = str_dupz(buf_str(&id)),
                                  .url    = str_dupz(json_text(h, "sourceURL")),
                                  .sheet  = true,
                                  .inside = json_true(h, "isInline")});
        buf_free(&id);
    } else if (str_eq(method, S("CSS.styleSheetChanged"))) {
        sheet_changed(v, json_text(p, "styleSheetId"), false);
    } else if (str_eq(method, S("CSS.styleSheetRemoved"))) {
        sheet_changed(v, json_text(p, "styleSheetId"), true);
    } else if (str_eq(method, S("Debugger.paused"))) {
        on_paused(v, p);
    } else if (str_eq(method, S("Debugger.resumed"))) {
        inspect_drop_frames(v);
    } else
        return;
    v->stale = true;
}

/**
 * Show where the script stands that has just stopped, and what it knows.
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_arrived(Inspect* v) {
    v->arrived = false;
    inspect_pane(v, INSPECT_SOURCES);
    show_frame(v);
    if (v->frames.p[0]->scopes.n)
        inspect_open_value(v, v->frames.p[0]->scopes.p[0]);
}

/**
 * Look for a text in all files.
 * @param v (Inspect*)
 * @param what (Str)
 * @return (void)
 */
static void search_all(Inspect* v, Str what) {
    found_drop(v);
    set_z(&v->found_for, what);
    v->stale = true;
    for (size_t i = 0; what.n && i < v->scripts.n && v->found.n < FOUND_MAX; i++) {
        IScript* s = v->scripts.p[i];
        if (s->text || s->sheet) {
            read_text(v, s);
            const int lines = itext_count(&s->plain);
            for (int k = 0; k < lines && v->found.n < FOUND_MAX; k++)
                if (itext_has(itext_at(&s->plain, k), what))
                    vec_push(&v->found, ((IFound){s, k + s->first,
                                                  str_dupz(str_cut(str_trim(itext_at(&s->plain, k)),
                                                                   FOUND_LONG))}));
            continue;
        }
        const Json* r =
            inspect_ask(v, "Debugger.searchInContent",
                        "{'scriptId':%z,'query':%s,'caseSensitive':false}", s->id, what);
        const Json* l = json_get(r, "result");
        for (const Json* e = l ? l->child : NULL; e && v->found.n < FOUND_MAX; e = e->next)
            vec_push(
                &v->found,
                ((IFound){s, inspect_int(e, "lineNumber", 0),
                          str_dupz(str_cut(str_trim(json_text(e, "lineContent")), FOUND_LONG))}));
    }
}

/**
 * InspectPanel.seek: the field looks through all files, or filters their list.
 * @param v (Inspect*)
 * @param go (bool)
 * @return (bool)
 */
static bool seek(Inspect* v, bool go) {
    if (v->searches && go)
        search_all(v, buf_str(&v->filter.text));
    return v->searches;
}

/**
 * Append a line about a breakpoint.
 * @param v (Inspect*)
 * @param b (const IBreak*)
 * @param i (int) its number in the list
 * @return (void)
 */
static void break_row(Inspect* v, const IBreak* b, int i) {
    IRow* r  = irow_add(&v->right, IR_OWN, NULL, 0);
    r->id    = BREAK_ROW;
    r->at    = (void*)(intptr_t)i;
    r->boxed = true;
    r->plain = true;
    r->box   = !b->off;
    irow_text(r, itext_name(str_c(b->file ? b->file : b->url)), INK_TEXT);
    irow_text(r, arena_printf(&v->rows, ":%d", (b->file ? b->line : b->at.line) + 1), INK_DIM);
    if (b->when)
        irow_text(r, arena_printf(&v->rows, "  %s %s", b->log ? tr("writes") : tr("if"), b->when),
                  INK_VALUE);
}

/**
 * Append the files, or what was found in them.
 * @param v (Inspect*)
 * @return (void)
 */
static void file_rows(Inspect* v) {
    const Str want = buf_str(&v->filter.text);
    IList* l       = &v->left;
    for (size_t i = 0; v->searches && i < v->found.n; i++) {
        const IFound* f = &v->found.p[i];
        if (!i || v->found.p[i - 1].in_ != f->in_)
            irow_text(irow_add(l, IR_HEAD, NULL, 0), itext_name(str_c(f->in_->url)), INK_TEXT);
        IRow* r = irow_add(l, IR_OWN, (void*)f, 0);
        r->id   = FOUND_ROW;
        irow_text(r, arena_printf(&v->rows, "%d  ", f->line + 1), INK_DIM);
        irow_text(r, str_c(f->text), INK_TEXT);
    }
    if (v->searches) {
        if (v->found.n >= FOUND_MAX)
            irow_note(l, "There is more: search for a longer text", INK_WARN);
        else if (!v->found.n)
            irow_note(l,
                      v->found_for && *v->found_for ? "No file has this in it"
                                                    : "Type a text and press Return",
                      INK_DIM);
        return;
    }
    for (size_t i = 0; i < v->scripts.n; i++) {
        IScript* s = v->scripts.p[i];
        if (!itext_has(str_c(s->url), want))
            continue;
        IRow* r = irow_add(l, IR_SCRIPT, s, s->of ? 1 : 0);
        if (s == v->script && !v->side)
            l->sel = (int)l->rows.n - 1;
        irow_text(r, itext_name(str_c(s->url)), s->of ? INK_NAME : INK_TEXT);
        if (s->first)
            irow_text(r, arena_printf(&v->rows, ":%d", s->first + 1), INK_DIM);
        if (s->sheet)
            r->end = s->inside ? S("<style>") : S("CSS");
    }
    if (!l->rows.n)
        irow_note(l, want.n ? "No file has this in its address" : "No files since this opened",
                  INK_DIM);
}

/**
 * InspectPanel.rows: files at the left; at the right what is watched, where a script stands, what
 * it knows, and the breakpoints.
 * @param v (Inspect*)
 * @return (void)
 */
static void rows(Inspect* v) {
    IList* l = &v->right;
    file_rows(v);
    if (v->frames.n) {
        irow_text(irow_add(l, IR_HEAD, NULL, 0),
                  !strcmp(v->why, "exception") ? S("Stopped at an error") : S("Stopped"), INK_TEXT);
        for (size_t i = 0; i < v->frames.n; i++) {
            IFrame* f  = v->frames.p[i];
            IScript* s = inspect_script(v, str_c(f->script));
            IPlace p   = {f->line, f->col};
            IRow* r    = irow_add(l, IR_FRAME, f, 0);
            to_origin(v, &s, &p);
            irow_text(r, *f->name ? str_c(f->name) : S("(top level)"),
                      (int)i == v->frame ? INK_NAME : INK_TEXT);
            if (s)
                r->end = arena_printf(&v->rows, STR_FMT ":%d",
                                      STR_ARG(str_cut(itext_name(str_c(s->url)), 40)), p.line + 1);
        }
        irow_text(irow_add(l, IR_HEAD, NULL, 0), S("Variables"), INK_TEXT);
        const IFrame* f = v->frames.p[v->frame];
        for (size_t k = 0; k < f->scopes.n; k++)
            irow_value(v, l, f->scopes.p[k], 0);
    }
    irow_text(irow_add(l, IR_HEAD, NULL, 0), S("Watch"), INK_TEXT);
    for (size_t i = 0; i < v->watch.n; i++) {
        const size_t from = l->rows.n;
        irow_value(v, l, v->watch.p[i], 0);
        if (from < l->rows.n && l->rows.p[from].fold < 0) {
            l->rows.p[from].kind = IR_OWN;
            l->rows.p[from].id   = WATCHED;
        }
    }
    IRow* more = irow_note(l, "Watch an expression", INK_NAME);
    more->kind = IR_OWN;
    more->id   = WATCH_NEW;
    irow_text(irow_add(l, IR_HEAD, NULL, 0), S("Breakpoints"), INK_TEXT);
    for (size_t i = 0; i < v->breaks.n; i++)
        break_row(v, &v->breaks.p[i], (int)i);
    if (!v->breaks.n)
        irow_note(l, "Click a line number to stop there", INK_DIM);
}

/**
 * Work out what is watched again.
 * @param v (Inspect*)
 * @return (void)
 */
static void watch_look(Inspect* v) {
    v->rewatch = false;
    for (size_t i = 0; i < v->watch.n; i++) {
        IValue* x = v->watch.p[i];
        const Json* r =
            v->frames.n
                ? inspect_want(v, "Debugger.evaluateOnCallFrame",
                               "{'callFrameId':%z,'expression':%z,'generatePreview':"
                               "true}",
                               v->frames.p[v->frame]->id, x->name)
                : inspect_want(v, "Runtime.evaluate",
                               "{'expression':%z,'generatePreview':true,'silent':true}", x->name);
        IValue* now = inspect_value(json_get(r, "result"), str_c(x->name), false);
        if (json_get(r, "exceptionDetails"))
            now->tone = INK_BAD;
        if (!r && v->late) {
            set_z(&now->text, S("\xe2\x80\xa6"));
            now->tone = INK_DIM;
        }
        inspect_value_free(x);
        v->watch.p[i] = now;
    }
    v->stale = true;
}

/**
 * Keep the text of a script within its ends.
 * @param v (Inspect*)
 * @return (void)
 */
static void settle_code(Inspect* v) {
    const f32 lines = v->script ? (f32)itext_count(shown_text(v->script)) : 0;
    v->code_y       = CLAMP(v->code_y, 0, MAX(0, lines * CODE_ROW + 8 - v->code.h));
    v->code_x       = MAX(0, v->code_x);
}

typedef enum { PART_CODE, PART_WORD, PART_TEXT, PART_COMMENT, PART_NUMBER } IPartKind;

/**
 * Tell whether a character is part of a name in a script.
 * @param c (char)
 * @return (bool)
 */
static bool in_name(char c) { return ch_alpha(c) || ch_digit(c) || c == '_' || c == '$'; }

/**
 * Tell whether a name is a word of the language.
 * @param name (Str)
 * @return (bool)
 */
static bool is_word(Str name) {
    static const char* const words[] = {
        "async",    "await",  "break",     "case",   "catch",      "class", "const",   "continue",
        "delete",   "do",     "else",      "export", "extends",    "false", "finally", "for",
        "function", "if",     "import",    "in",     "instanceof", "let",   "new",     "null",
        "of",       "return", "static",    "super",  "switch",     "this",  "throw",   "true",
        "try",      "typeof", "undefined", "var",    "void",       "while", "yield",   "default"};
    for (size_t i = 0; i < ARRAY_LEN(words); i++)
        if (str_eq(name, str_c(words[i])))
            return true;
    return false;
}

/**
 * Return where a stretch of one color ends in a line of code.
 * @param s (Str)
 * @param at (size_t)
 * @param kind (IPartKind*)
 * @return (size_t)
 */
static size_t part_end(Str s, size_t at, IPartKind* kind) {
    const char c = s.p[at];
    size_t end   = at + 1;
    *kind        = PART_CODE;
    if (c == '/' && end < s.n && (s.p[end] == '/' || s.p[end] == '*')) {
        const ptrdiff_t stop = s.p[end] == '*' ? str_find(str_sub(s, at + 2, s.n), S("*/")) : -1;
        *kind                = PART_COMMENT;
        return stop < 0 ? s.n : at + 4 + (size_t)stop;
    }
    if (c == '"' || c == '\'' || c == '`') {
        while (end < s.n && s.p[end] != c)
            end += s.p[end] == '\\' ? 2 : 1;
        *kind = PART_TEXT;
        return MIN(end + 1, s.n);
    }
    if (!in_name(c)) {
        while (end < s.n && !in_name(s.p[end]) && !strchr("/\"'`", s.p[end]))
            end++;
        return end;
    }
    while (end < s.n && (in_name(s.p[end]) || (ch_digit(c) && s.p[end] == '.')))
        end++;
    *kind = ch_digit(c) ? PART_NUMBER : is_word(str_sub(s, at, end)) ? PART_WORD : PART_CODE;
    return end;
}

/**
 * Draw a line of code.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (Rect) its place, which is not clipped here
 * @param s (Str) what of it can be seen
 * @return (void)
 */
static void paint_line(Canvas* c, const Theme* t, Rect r, Str s) {
    const Color of[] = {t->text, t->link, t->ok, t->dim, t->ok};
    for (size_t at = 0; at < s.n;) {
        IPartKind kind;
        const size_t end = part_end(s, at, &kind);
        r.x += ui_text(c, r, str_sub(s, at, end), T_CODE, of[kind], TX_CLIP);
        at = end;
    }
}

/**
 * InspectPanel.paint: the file that is chosen, with the numbers of its lines, breakpoints and where
 * it stands.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (Inspect*)
 * @return (void)
 */
static void paint(Win* w, Canvas* c, const Theme* t, Inspect* v) {
    const Rect o     = v->code;
    const IScript* s = v->script;
    if (rect_empty(o))
        return;
    if (!s || !s->text) {
        ui_text(c, o, S("Choose a file"), T_NOTE, t->dim, TX_CENTER);
        return;
    }
    settle_code(v);
    const IText* x  = shown_text(s);
    const f32 one   = ui_text_w(S("0000000000"), T_CODE) / 10;
    const int first = MAX(0, (int)(v->code_y / CODE_ROW)), lines = itext_count(x);
    int now = -1;
    if (v->frames.n) {
        const IFrame* f = v->frames.p[v->frame];
        IScript* at     = inspect_script(v, str_c(f->script));
        IPlace p        = {f->line, f->col};
        if (at != s)
            to_origin(v, &at, &p);
        now = at == s ? line_with(s, p) : -1;
    }
    canvas_save(c);
    canvas_clip_rect(c, o);
    for (int i = first; i < first + (int)(o.h / CODE_ROW) + 2 && i < lines; i++) {
        const Rect q    = {o.x, o.y + 4 + (f32)i * CODE_ROW - v->code_y, o.w, CODE_ROW};
        const Rect text = {q.x + GUTTER, q.y, q.w - GUTTER, q.h};
        const Str l     = itext_at(x, i);
        size_t at       = (size_t)(v->code_x / one);
        const IBreak* b = break_on(v, s, i);
        char num[16];
        snprintf(num, sizeof num, "%d", place_of(s, i).line + 1);
        if (i == now)
            ui_rrect(c, q, 0, col_a(t->accent, .20f));
        else if (i == v->code_line)
            ui_rrect(c, q, 0, col_a(t->text, v->side == 2 ? .10f : .05f));
        if (b)
            ui_rrect(c, (Rect){q.x + 6, q.y + 1, GUTTER - 14, q.h - 2}, 5,
                     col_a(b->when ? t->ok : t->accent, b->off ? .35f : 1));
        ui_text(c, (Rect){q.x + 6, q.y, GUTTER - 18, q.h}, str_c(num), (TextStyle){11, 400, true},
                b && !b->off ? t->on_accent : t->dim, TX_RIGHT);
        while (at < l.n && ((u8)l.p[at] & 0xC0) == 0x80)
            at++;
        if (at >= l.n)
            continue;
        canvas_save(c);
        canvas_clip_rect(c, text);
        paint_line(c, t, (Rect){text.x - fmodf(v->code_x, one), text.y, text.w + one, text.h},
                   str_cut(str_sub(l, at, l.n), (size_t)(text.w / one) * 2 + 8));
        canvas_restore(c);
    }
    canvas_restore(c);
    UNUSED(w);
}

/**
 * Let a script that stands still go on, or stop the next one.
 * @param v (Inspect*)
 * @param i (int) RESUME...
 * @return (void)
 */
static void go_on(Inspect* v, int i) {
    static const char* const how[] = {"Debugger.resume", "Debugger.stepOver", "Debugger.stepInto",
                                      "Debugger.stepOut"};
    inspect_ask(v, v->frames.n ? how[i - RESUME] : "Debugger.pause", "{}");
}

/**
 * InspectPanel.key: the keys of the debugger: F8 goes on, F10 steps over, F11 into, with Shift out.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param k (const KeyInfo*)
 * @param dn (bool)
 * @return (bool) whether the key was for this
 */
static bool key(Win* w, Inspect* v, const KeyInfo* k, bool dn) {
    UNUSED(w);
    const int i = !v->debugs                 ? 0
                  : str_eq(k->key, S("F8"))  ? RESUME
                  : !v->frames.n             ? 0
                  : str_eq(k->key, S("F10")) ? OVER
                  : str_eq(k->key, S("F11")) ? (k->shift ? OUT : INTO)
                                             : 0;
    if (i && dn)
        go_on(v, i);
    return i != 0;
}

/**
 * InspectPanel.shown: the debugger is switched on when its panel is opened first, as scripts run
 * slower with it.
 * @param v (Inspect*)
 * @return (void)
 */
static void shown(Inspect* v) {
    if (!v->debugs)
        v->debugs = inspect_ask(v, "Debugger.enable", "{}") != NULL;
    inspect_know_sheets(v);
    v->rewatch = true;
}

/**
 * Have style sheets among the files.
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_know_sheets(Inspect* v) {
    if (!v->sheets)
        v->sheets = inspect_ask(v, "CSS.enable", "{}") != NULL;
}

/**
 * InspectPanel.tools.
 * @param v (const Inspect*)
 * @param out (ITool*)
 * @return (int)
 */
static int tools(const Inspect* v, ITool* out) {
    static const char* const throws[] = {"Errors: No", "Errors: Uncaught", "Errors: All"};
    int n                             = 0;
    out[n++]                          = (ITool){"Files", NULL, FILES, !v->searches, true};
    out[n++] = (ITool){"Search", "Search in all files", SEARCH, v->searches, true};
    out[n++] = v->frames.n
                   ? (ITool){"Resume", "Let the script go on", RESUME, false, false}
                   : (ITool){"Pause", "Stop at the next line that runs", RESUME, false, false};
    if (v->frames.n) {
        out[n++] = (ITool){"Over", "Go to the next line", OVER, false, false};
        out[n++] = (ITool){"Into", "Go into the function that is called", INTO, false, false};
        out[n++] = (ITool){"Out", "Go on until the function returns", OUT, false, false};
    }
    out[n++] = (ITool){throws[v->throws], "Which errors stop a script", THROWS, false, false};
    if (v->script && v->script->text)
        out[n++] = (ITool){"Readable", "Lay the text out so that it can be read", NICE,
                           v->script->shows_nice, false};
    return n;
}

/**
 * Lay the file on show out anew, or show it as it is.
 * @param v (Inspect*)
 * @return (void)
 */
static void flip_nice(Inspect* v) {
    IScript* s     = v->script;
    const IPlace p = place_of(s, v->code_line);
    if (!s->nice.text)
        itext_nice(&s->nice, str_c(s->text), s->sheet);
    s->shows_nice = !s->shows_nice;
    show(v, s, p);
}

/**
 * InspectPanel.act.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param id (int)
 * @return (void)
 */
static void act(Win* w, Inspect* v, int id) {
    static const char* const states[] = {"none", "uncaught", "all"};
    if (id >= RESUME && id <= OUT)
        go_on(v, id);
    else if (id == THROWS) {
        v->throws = (u8)((v->throws + 1) % 3);
        inspect_ask(v, "Debugger.setPauseOnExceptions", "{'state':%z}", states[v->throws]);
    } else if (id == NICE)
        flip_nice(v);
    else {
        v->searches = id == SEARCH;
        field_set(&v->filter, str_c(v->searches ? v->found_for : NULL), true);
        inspect_enter(w, v, v->searches ? IF_FILTER : IF_NONE);
    }
}

/**
 * InspectPanel.place.
 * @param v (Inspect*)
 * @param r (Rect)
 * @return (void)
 */
static void place(Inspect* v, Rect r) {
    if (inspect_tall(v)) {
        const f32 high = roundf(r.h * .5f), half = roundf(r.w * .42f);
        v->code    = (Rect){r.x, r.y, r.w, high};
        v->left.r  = (Rect){r.x, r.y + high, half, r.h - high};
        v->right.r = (Rect){r.x + half, r.y + high, r.w - half, r.h - high};
        return;
    }
    const f32 left = roundf(MIN(r.w * .24f, 260)), right = roundf(MIN(r.w * .34f, 340));
    v->left.r  = (Rect){r.x, r.y, left, r.h};
    v->code    = (Rect){r.x + left, r.y, MAX(0, r.w - left - right), r.h};
    v->right.r = (Rect){r.x + r.w - right, r.y, right, r.h};
}

/**
 * InspectPanel.look.
 * @param v (Inspect*)
 * @return (void)
 */
static void look(Inspect* v) {
    inspect_know_sheets(v);
    if (v->rewatch)
        watch_look(v);
    IScript* s = v->script;
    if (s && (s->sheet || s->waits) && !s->text)
        read_text(v, s);
    if (s && s->map && !s->asked)
        iload_map(v, s);
}

/**
 * InspectPanel.press: a line number is a place to stop at.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param x (f32)
 * @param y (f32)
 * @param clicks (int)
 * @return (bool)
 */
static bool press(Win* w, Inspect* v, f32 x, f32 y, int clicks) {
    UNUSED(w);
    UNUSED(clicks);
    if (!in(v->code, x, y) || !v->script)
        return false;
    const int i = (int)((y - v->code.y - 4 + v->code_y) / CODE_ROW);
    if (i < 0 || i >= itext_count(shown_text(v->script)))
        return true;
    v->side      = 2;
    v->code_line = i;
    if (x < v->code.x + GUTTER && !v->by_menu)
        flip_break(v, i);
    return true;
}

/**
 * InspectPanel.row: a file, something that was found, a function of the script that stands still,
 * a breakpoint, an expression that is watched.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param r (IRow)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
static void row(Win* w, Inspect* v, IRow r, IPart on, int clicks) {
    UNUSED(clicks);
    if (r.kind == IR_SCRIPT)
        inspect_show_script(v, r.at, -1);
    else if (r.kind == IR_FRAME) {
        for (size_t k = 0; k < v->frames.n; k++)
            if (v->frames.p[k] == r.at)
                v->frame = (int)k;
        show_frame(v);
    } else if (r.id == FOUND_ROW) {
        const IFound* f = r.at;
        inspect_show_script(v, f->in_, f->line);
    } else if (r.id == WATCH_NEW)
        inspect_edit_text(w, v, "watch", S(""), false);
    else if (r.id == BREAK_ROW && (size_t)(intptr_t)r.at < v->breaks.n) {
        IBreak* b = &v->breaks.p[(intptr_t)r.at];
        if (on == ION_BOX) {
            switch_break(v, b);
            return;
        }
        for (size_t i = 0; i < v->scripts.n; i++) {
            IScript* s = v->scripts.p[i];
            if (b->file ? s->of && !strcmp(s->url, b->file) : !s->of && !strcmp(s->url, b->url)) {
                show(v, s, b->file ? (IPlace){b->line, 0} : b->at);
                return;
            }
        }
    }
}

/**
 * InspectPanel.done: a condition, a text for the console, or an expression to watch was typed.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param text (Str)
 * @return (bool)
 */
static bool done(Win* w, Inspect* v, Str text) {
    UNUSED(w);
    text = str_trim(text);
    if (strcmp(v->editing, "watch") != 0) {
        if (text.n)
            set_break(v, v->asked_line, text, !strcmp(v->editing, "log"));
        return true;
    }
    if (!text.n || v->watch.n >= WATCH_MAX)
        return true;
    IValue* x = xcalloc(1, sizeof *x);
    *x        = (IValue){.name = str_dupz(text), .text = str_dupz(S(""))};
    vec_push(&v->watch, x);
    v->rewatch = true;
    return true;
}

/**
 * Take the expression or the breakpoint away that the keys are on.
 * @param v (Inspect*)
 * @return (void)
 */
static void remove_row(Inspect* v) {
    if (v->right.sel < 0 || v->right.sel >= (int)v->right.rows.n)
        return;
    const IRow r = v->right.rows.p[v->right.sel];
    v->stale     = true;
    if (r.kind == IR_OWN && r.id == BREAK_ROW && (size_t)(intptr_t)r.at < v->breaks.n)
        break_drop(v, &v->breaks.p[(intptr_t)r.at]);
    for (size_t i = 0; i < v->watch.n; i++)
        if (v->watch.p[i] == r.at) {
            inspect_value_free(v->watch.p[i]);
            vec_remove(&v->watch, i);
            return;
        }
}

/**
 * InspectPanel.edit: the arrows go through the text, Return stops there.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool edit(Win* w, Inspect* v, Str cmd) {
    if (v->side == 1 && str_starts(cmd, S("delete"))) {
        remove_row(v);
        return true;
    }
    if (v->side != 2 || !v->script)
        return false;
    const int page = MAX(1, (int)(v->code.h / CODE_ROW) - 1),
              n    = itext_count(shown_text(v->script)),
              by   = str_eq(cmd, S("moveUp"))          ? -1
                     : str_eq(cmd, S("moveDown"))      ? 1
                     : str_find(cmd, S("ageUp")) > 0   ? -page
                     : str_find(cmd, S("ageDown")) > 0 ? page
                                                       : 0;
    if (by) {
        v->code_line = CLAMP(v->code_line + by, 0, MAX(0, n - 1));
        const f32 y  = (f32)v->code_line * CODE_ROW;
        v->code_y    = CLAMP(v->code_y, y + 2 * CODE_ROW - v->code.h, y);
        settle_code(v);
    } else if (str_eq(cmd, S("moveLeft")) || str_eq(cmd, S("moveRight")))
        v->code_x = MAX(0, v->code_x + (str_eq(cmd, S("moveLeft")) ? -40 : 40));
    else if (str_eq(cmd, S("insertNewline")))
        line_menu(w, v, v->code.x + GUTTER,
                  v->code.y + 4 + (f32)(v->code_line + 1) * CODE_ROW - v->code_y);
    else
        return false;
    return true;
}

/**
 * InspectPanel.wheel.
 * @param v (Inspect*)
 * @param x (f32)
 * @param y (f32)
 * @param dx (f32)
 * @param dy (f32)
 * @return (bool)
 */
static bool wheel(Inspect* v, f32 x, f32 y, f32 dx, f32 dy) {
    if (!in(v->code, x, y))
        return false;
    v->code_y += dy;
    v->code_x += dx;
    settle_code(v);
    return true;
}

/**
 * InspectPanel.anew: another document is there.
 * @param v (Inspect*)
 * @return (void)
 */
static void anew(Inspect* v) {
    inspect_drop_scripts(v);
    v->sheets = false;
}

/**
 * InspectPanel.end.
 * @param v (Inspect*)
 * @return (void)
 */
static void end(Inspect* v) {
    inspect_drop_scripts(v);
    for (size_t i = 0; i < v->breaks.n; i++) {
        free(v->breaks.p[i].id);
        free(v->breaks.p[i].url);
        free(v->breaks.p[i].when);
        free(v->breaks.p[i].file);
    }
    while (v->watch.n)
        inspect_value_free(vec_pop(&v->watch));
    vec_free(&v->watch);
    vec_free(&v->scripts);
    vec_free(&v->frames);
    vec_free(&v->breaks);
    free(v->found_for);
    free(v->why);
}

const InspectPanel inspect_sources = {.name  = "Sources",
                                      .find  = "Search",
                                      .tools = tools,
                                      .act   = act,
                                      .place = place,
                                      .shown = shown,
                                      .look  = look,
                                      .rows  = rows,
                                      .paint = paint,
                                      .press = press,
                                      .row   = row,
                                      .edit  = edit,
                                      .key   = key,
                                      .done  = done,
                                      .seek  = seek,
                                      .menu  = line_menu,
                                      .wheel = wheel,
                                      .event = on_event,
                                      .anew  = anew,
                                      .end   = end};
