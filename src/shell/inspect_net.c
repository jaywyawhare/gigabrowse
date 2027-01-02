#include "inspect.h"
#include "kit.h"
#include "words.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum {
    REQS_MAX  = 2000,
    MSGS_MAX  = 1000,
    MSG_CUT   = 4000,
    MSGS_HELD = 2 << 20,
    KIND_ALL  = 0,
    HEADERS   = 20,
    BACK,
    RESPONSE,
    COPY,
    BLOCK,
    KEEP,
    FRESH,
    SPEED,
    SAVE,
    BLOCKED
};

typedef struct NetPane {
    int kind;
    bool keep, fresh;
    int speed;
    size_t lost;
    f64 from, to;
    VEC(char*) blocked;
} NetPane;

static const struct {
    const char *name, *types;
} kinds[] = {{"All", ""},
             {"Page", "|Document|"},
             {"Style", "|Stylesheet|"},
             {"Script", "|Script|"},
             {"Images", "|Image|"},
             {"Fonts", "|Font|"},
             {"Media", "|Media|TextTrack|"},
             {"Fetch", "|Fetch|EventSource|"},
             {"Sockets", "|websocket|"},
             {"Other", ""}};

static const struct {
    const char* name;
    int delay, down, up;
    bool none;
} speeds[] = {{"Full speed", 0, 0, 0, false},
              {"Fast 4G", 165, 1012500, 168750, false},
              {"Slow 4G", 563, 180000, 84375, false},
              {"3G", 2000, 50000, 50000, false},
              {"No network", 0, 0, 0, true}};

/**
 * Return what the panel has of its own.
 * @param v (Inspect*)
 * @return (NetPane*)
 */
static NetPane* own(Inspect* v) {
    if (!v->own[INSPECT_NETWORK])
        v->own[INSPECT_NETWORK] = xcalloc(1, sizeof(NetPane));
    return v->own[INSPECT_NETWORK];
}

/**
 * Free a request.
 * @param r (IReq*)
 * @return (void)
 */
static void req_free(IReq* r) {
    char* const all[] = {r->id,   r->url, r->method, r->type, r->mime,     r->error,
                         r->sent, r->got, r->posted, r->who,  r->protocol, r->stack};
    for (size_t k = 0; k < ARRAY_LEN(all); k++)
        free(all[k]);
    for (size_t i = 0; i < r->msgs.n; i++)
        free(r->msgs.p[i].text);
    vec_free(&r->msgs);
    free(r);
}

/**
 * Forget all requests.
 * @param v (Inspect*)
 * @return (void)
 */
static void reqs_drop(Inspect* v) {
    for (size_t i = 0; i < v->reqs.n; i++)
        req_free(v->reqs.p[i]);
    v->reqs.n    = 0;
    own(v)->lost = 0;
    v->req       = NULL;
    set_z(&v->body, S(""));
    v->stale = true;
}

/**
 * Write headers as lines.
 * @param h (const Json*) an object
 * @return (char*)
 */
static char* header_lines(const Json* h) {
    Buf b = {0};
    for (const Json* e = h ? h->child : NULL; e; e = e->next)
        buf_printf(&b, STR_FMT ": " STR_FMT "\n", STR_ARG(e->key), STR_ARG(e->text));
    char* z = str_dupz(buf_str(&b));
    buf_free(&b);
    return z;
}

/**
 * Take what an answer says about itself.
 * @param r (IReq*)
 * @param a (const Json*) a Response
 * @return (void)
 */
static void take_answer(IReq* r, const Json* a) {
    r->status = (int)json_num(a, "status", 0);
    r->cached = json_true(a, "fromDiskCache");
    set_z(&r->mime, json_text(a, "mimeType"));
    set_z(&r->protocol, json_text(a, "protocol"));
    free(r->got);
    r->got = header_lines(json_get(a, "headers"));
}

/**
 * Return the name of a file for a narrow column: that of the page itself is "/".
 * @param url (Str)
 * @return (Str)
 */
static Str file_of(Str url) {
    return str_ends(url, S("/")) ? S("/") : str_cut(itext_name(url), 60);
}

/**
 * Note who asked for a request: a place in a file, and all functions that were at work.
 * @param r (IReq*)
 * @param i (const Json*) an Initiator
 * @return (void)
 */
static void take_who(IReq* r, const Json* i) {
    const Json* l = json_get(json_get(i, "stack"), "callFrames");
    Buf b = {0}, one = {0};
    for (const Json* e = l ? l->child : NULL; e; e = e->next) {
        const Str name = json_text(e, "functionName"), url = json_text(e, "url");
        const int line = (int)json_num(e, "lineNumber", 0) + 1;
        if (!one.n)
            buf_printf(&one, STR_FMT ":%d", STR_ARG(file_of(url)), line);
        buf_printf(&b, STR_FMT ": " STR_FMT ":%d\n", STR_ARG(name.n ? name : S("(top level)")),
                   STR_ARG(url), line);
    }
    if (!one.n && json_text(i, "url").n && json_get(i, "lineNumber")) {
        const Str url  = json_text(i, "url");
        const int line = (int)json_num(i, "lineNumber", 0) + 1;
        buf_printf(&one, STR_FMT ":%d", STR_ARG(file_of(url)), line);
        if (str_eq(json_text(i, "type"), S("parser")))
            buf_printf(&b, "HTML: " STR_FMT ":%d\n", STR_ARG(url), line);
        else
            one.n = 0;
    }
    r->who   = one.n ? str_dupz(buf_str(&one)) : NULL;
    r->stack = b.n ? str_dupz(buf_str(&b)) : NULL;
    buf_free(&b);
    buf_free(&one);
}

/**
 * Add a request to the list; the oldest of too many goes.
 * @param v (Inspect*)
 * @param r (IReq)
 * @return (IReq*)
 */
static IReq* req_add(Inspect* v, IReq r) {
    if (v->reqs.n >= REQS_MAX) {
        if (v->req == v->reqs.p[0])
            v->req = NULL;
        req_free(v->reqs.p[0]);
        vec_remove(&v->reqs, 0);
        own(v)->lost++;
    }
    IReq* q = xcalloc(1, sizeof *q);
    *q      = r;
    vec_push(&v->reqs, q);
    v->stale = true;
    return q;
}

/**
 * Add a request that has gone out.
 * @param v (Inspect*)
 * @param p (const Json*)
 * @param main (bool) for the page of the tab
 * @return (void)
 */
static void on_sent(Inspect* v, const Json* p, bool main) {
    const Json *q = json_get(p, "request"), *led = json_get(p, "redirectResponse");
    f64 now = json_num(p, "timestamp", 0);
    if (led && v->reqs.n) {
        for (size_t i = v->reqs.n; i-- > 0;)
            if (str_eq(json_text(p, "requestId"), str_c(v->reqs.p[i]->id))) {
                take_answer(v->reqs.p[i], led);
                v->reqs.p[i]->answered = v->reqs.p[i]->ended = now;
                break;
            }
    } else if (main && str_ieq(json_text(p, "type"), S("document")) && !own(v)->keep)
        reqs_drop(v);
    IReq* r = req_add(v, (IReq){.id     = str_dupz(json_text(p, "requestId")),
                                .url    = str_dupz(json_text(q, "url")),
                                .method = str_dupz(json_text(q, "method")),
                                .type   = str_dupz(json_text(p, "type")),
                                .sent   = header_lines(json_get(q, "headers")),
                                .posted = inspect_copy(q, "postData"),
                                .when   = json_num(p, "wallTime", 0),
                                .began  = now});
    take_who(r, json_get(p, "initiator"));
}

/**
 * Keep a message of a WebSocket; the oldest go when there are too many.
 * @param r (IReq*)
 * @param p (const Json*) of the event
 * @param sent (bool)
 * @return (void)
 */
static void add_message(IReq* r, const Json* p, bool sent) {
    const Json* a  = json_get(p, "response");
    const Str text = json_text(a, "payloadData"), cut = str_cut(text, MSG_CUT);
    const bool code = (int)json_num(a, "opcode", 1) == 2;
    vec_push(&r->msgs, (IMsg){.text   = str_dupz(cut),
                              .size   = code ? text.n / 4 * 3 : text.n,
                              .at     = json_num(p, "timestamp", 0),
                              .sent   = sent,
                              .binary = code});
    r->held += cut.n;
    r->size += (f64)vec_last(&r->msgs).size;
    while (r->msgs.n > MSGS_MAX || r->held > MSGS_HELD) {
        r->held -= strlen(r->msgs.p[0].text);
        free(r->msgs.p[0].text);
        vec_remove(&r->msgs, 0);
        r->lost++;
    }
}

/**
 * Follow a WebSocket.
 * @param v (Inspect*)
 * @param r (IReq*) NULL: it is new
 * @param what (Str) the event
 * @param p (const Json*)
 * @return (void)
 */
static void on_socket(Inspect* v, IReq* r, Str what, const Json* p) {
    const f64 now = json_num(p, "timestamp", 0);
    if (str_eq(what, S("webSocketCreated"))) {
        r = req_add(v, (IReq){.id     = str_dupz(json_text(p, "requestId")),
                              .url    = str_dupz(json_text(p, "url")),
                              .method = str_dupz(S("GET")),
                              .type   = str_dupz(S("websocket")),
                              .when   = wall_ms() / 1000,
                              .began  = now});
        take_who(r, json_get(p, "initiator"));
        return;
    }
    if (!r)
        return;
    if (str_eq(what, S("webSocketHandshakeResponseReceived"))) {
        take_answer(r, json_get(p, "response"));
        r->answered = now;
    } else if (str_starts(what, S("webSocketFrameSent")))
        add_message(r, p, true);
    else if (str_starts(what, S("webSocketFrameReceived")))
        add_message(r, p, false);
    else if (str_eq(what, S("webSocketFrameError")))
        set_z(&r->error, S("Connection failed"));
    else if (str_eq(what, S("webSocketClosed")))
        r->ended = now;
    v->stale |= v->pane == INSPECT_NETWORK;
}

/**
 * Follow a WebTransport session.
 * @param v (Inspect*)
 * @param r (IReq*) NULL: it is new
 * @param what (Str) the event
 * @param p (const Json*)
 * @return (void)
 */
static void on_session(Inspect* v, IReq* r, Str what, const Json* p) {
    const f64 now = json_num(p, "timestamp", 0);
    if (str_eq(what, S("webTransportCreated")))
        req_add(v, (IReq){.id     = str_dupz(json_text(p, "transportId")),
                          .url    = str_dupz(json_text(p, "url")),
                          .method = str_dupz(S("CONNECT")),
                          .type   = str_dupz(S("webtransport")),
                          .when   = wall_ms() / 1000,
                          .began  = now});
    else if (r && str_eq(what, S("webTransportConnectionEstablished"))) {
        r->status   = 200;
        r->answered = now;
    } else if (r) {
        if (!r->answered)
            set_z(&r->error, S("Connection failed"));
        r->ended = now;
    }
    v->stale |= v->pane == INSPECT_NETWORK;
}

/**
 * Follow a request.
 * @param v (Inspect*)
 * @param method (Str)
 * @param p (const Json*)
 * @return (void)
 */
static void on_network(Inspect* v, Str method, const Json* p) {
    if (!str_starts(method, S("Network.")))
        return;
    const Str what = str_sub(method, 8, method.n);
    if (str_eq(what, S("requestWillBeSent"))) {
        Buf id       = {0};
        const Tab* t = dev_tab(v->tab);
        if (t && t->page)
            dev_frame_id(t->page, &id);
        on_sent(v, p, str_eq(json_text(p, "frameId"), buf_str(&id)));
        buf_free(&id);
        v->stale = true;
        return;
    }
    const Str id = str_starts(what, S("webTransport")) ? json_text(p, "transportId")
                                                       : json_text(p, "requestId");
    IReq* r      = NULL;
    for (size_t i = v->reqs.n; i-- > 0 && !r;)
        if (str_eq(id, str_c(v->reqs.p[i]->id)))
            r = v->reqs.p[i];
    if (str_starts(what, S("webSocket"))) {
        on_socket(v, r, what, p);
        return;
    }
    if (str_starts(what, S("webTransport"))) {
        on_session(v, r, what, p);
        return;
    }
    if (!r)
        return;
    f64 now = json_num(p, "timestamp", 0);
    if (str_eq(what, S("requestWillBeSentExtraInfo"))) {
        free(r->sent);
        r->sent = header_lines(json_get(p, "headers"));
    } else if (str_eq(what, S("responseReceived"))) {
        take_answer(r, json_get(p, "response"));
        r->answered = now;
    } else if (str_eq(what, S("dataReceived")))
        r->size += json_num(p, "dataLength", 0);
    else if (str_eq(what, S("loadingFinished"))) {
        r->ended = now;
        r->wire  = json_num(p, "encodedDataLength", 0);
    } else if (str_eq(what, S("loadingFailed"))) {
        r->ended = now;
        set_z(&r->error,
              json_text(p, "blockedReason").n ? S("Blocked by you") : json_text(p, "errorText"));
    }
    v->stale |= v->pane == INSPECT_NETWORK;
}

/**
 * Show what is known of a request.
 * @param v (Inspect*)
 * @param r (IReq*) or NULL
 * @return (void)
 */
static void show_req(Inspect* v, IReq* r) {
    v->req = r;
    free(v->body);
    v->body         = NULL;
    v->right.scroll = 0;
    v->stale        = true;
}

/**
 * Tell whether a request is one of those that are to be shown.
 * @param v (Inspect*)
 * @param q (const IReq*)
 * @return (bool)
 */
static bool is_wanted(Inspect* v, const IReq* q) {
    const Str want = buf_str(&v->filter.text);
    const int kind = own(v)->kind;
    if (kind) {
        Buf b = {0};
        buf_printf(&b, "|%s|", q->type);
        bool is = str_find(str_c(kinds[kind].types), buf_str(&b)) >= 0;
        if (kind == ARRAY_LEN(kinds) - 1)
            for (size_t i = is = true; i + 1 < ARRAY_LEN(kinds); i++)
                is &= str_find(str_c(kinds[i].types), buf_str(&b)) < 0;
        buf_free(&b);
        if (!is)
            return false;
    }
    return itext_has(str_c(q->url), want) || itext_has(str_c(q->type), want);
}

/**
 * Make the line of a request.
 * @param v (Inspect*)
 * @param q (IReq*)
 * @return (void)
 */
static void request_row(Inspect* v, IReq* q) {
    const bool bad = q->error || q->status >= 400;
    Buf b          = {0};
    IRow* r        = irow_add(&v->left, IR_OWN, q, 0);
    if (q == v->req)
        v->left.sel = (int)v->left.rows.n - 1;
    const Str name = itext_name(str_c(q->url));
    irow_text(r, name.n ? name : S("/"), bad ? INK_BAD : INK_TEXT);
    irow_text(r,
              q->error    ? S("failed")
              : q->status ? arena_printf(&v->rows, "%d", q->status)
                          : S("\xE2\x80\xA6"),
              bad ? INK_BAD : INK_DIM);
    irow_text(r, q->who ? str_c(q->who) : S("\xE2\x80\x93"), INK_DIM);
    if (q->cached)
        buf_puts(&b, tr_text(S("cache")));
    else
        size_text(&b, (i64)(q->wire > 0 ? q->wire : q->size));
    irow_text(r, arena_str(&v->rows, buf_str(&b)), INK_DIM);
    irow_text(r,
              q->ended > 0
                  ? arena_printf(&v->rows, tr("%.0f ms"), MAX(0, (q->ended - q->began) * 1000))
                  : S("\xE2\x80\xA6"),
              INK_DIM);
    buf_free(&b);
}

/**
 * Make the lines of the requests, those that the filter fits; the columns are drawn below.
 * @param v (Inspect*)
 * @return (void)
 */
static void request_rows(Inspect* v) {
    NetPane* n = own(v);
    n->from    = INFINITY;
    n->to      = 0;
    if (n->lost) {
        IRow* r  = irow_add(&v->left, IR_NOTE, NULL, 0);
        r->plain = true;
        irow_text(r, arena_printf(&v->rows, tr("%d earlier requests were dropped"), (int)n->lost),
                  INK_DIM);
    }
    for (size_t i = 0; i < v->reqs.n; i++) {
        IReq* q = v->reqs.p[i];
        if (!is_wanted(v, q))
            continue;
        n->from = MIN(n->from, q->began);
        n->to   = MAX(n->to, MAX(q->began, MAX(q->answered, q->ended)));
        request_row(v, q);
    }
    if (!v->left.rows.n)
        irow_note(&v->left,
                  v->reqs.n ? "No request fits the filter"
                            : "Requests appear here from now on. Reload the page to see them all",
                  INK_DIM);
}

/**
 * Append a heading and headers below it.
 * @param v (Inspect*)
 * @param head (const char*)
 * @param lines (const char*) or NULL
 * @return (void)
 */
static void headers_part(Inspect* v, const char* head, const char* lines) {
    if (!lines || !*lines)
        return;
    irow_text(irow_add(&v->right, IR_HEAD, NULL, 0), str_c(head), INK_TEXT);
    irow_lines(&v->right, str_c(lines), true);
}

/**
 * Make the lines of what went over a WebSocket.
 * @param v (Inspect*)
 * @param q (const IReq*)
 * @return (void)
 */
static void message_rows(Inspect* v, const IReq* q) {
    if (q->lost) {
        IRow* r  = irow_add(&v->right, IR_NOTE, NULL, 0);
        r->plain = true;
        irow_text(r, arena_printf(&v->rows, tr("%d earlier messages were dropped"), (int)q->lost),
                  INK_DIM);
    }
    for (size_t i = 0; i < q->msgs.n; i++) {
        const IMsg* m = &q->msgs.p[i];
        IRow* r       = irow_add(&v->right, IR_NOTE, NULL, 0);
        Buf b         = {0};
        size_text(&b, (i64)m->size);
        irow_text(r, m->sent ? S("\xE2\x86\x91 ") : S("\xE2\x86\x93 "),
                  m->sent ? INK_VALUE : INK_NAME);
        if (m->binary)
            irow_text(r, S("base64 "), INK_DIM);
        irow_text(r, itext_line(&v->rows, str_c(m->text)), INK_TEXT);
        r->end = arena_printf(&v->rows, STR_FMT "  +%.2fs", STR_ARG(buf_str(&b)),
                              MAX(0, m->at - q->began));
        buf_free(&b);
    }
    if (!v->right.rows.n)
        irow_note(&v->right, "No messages yet", INK_DIM);
}

/**
 * Make the lines about the request that is chosen.
 * @param v (Inspect*)
 * @return (void)
 */
static void detail_rows(Inspect* v) {
    const IReq* q = v->req;
    if (!q)
        return;
    if (v->sub[INSPECT_NETWORK] == 1 && !strcmp(q->type, "websocket")) {
        message_rows(v, q);
        return;
    }
    if (v->sub[INSPECT_NETWORK] == 1) {
        if (v->body)
            irow_lines(&v->right, str_c(v->body), false);
        if (!v->right.rows.n)
            irow_note(&v->right, v->body ? "The response is empty" : "It has not come yet",
                      INK_DIM);
        return;
    }
    Str all = arena_printf(&v->rows, tr("Address: %s\nMethod: %s\nStatus: %d\nType: %s\n"), q->url,
                           q->method, q->status, q->mime ? q->mime : "");
    irow_text(irow_add(&v->right, IR_HEAD, NULL, 0), S("Request"), INK_TEXT);
    irow_lines(&v->right, all, true);
    if (q->error)
        irow_lines(&v->right, arena_printf(&v->rows, tr("Error: %s\n"), q->error), true);
    if (q->answered > 0)
        irow_lines(&v->right,
                   arena_printf(&v->rows, tr("Waited: %.0f ms\nReceived in: %.0f ms\n"),
                                MAX(0, (q->answered - q->began) * 1000),
                                MAX(0, (q->ended - q->answered) * 1000)),
                   true);
    Buf b = {0};
    size_text(&b, (i64)q->size);
    if (q->wire > 0 && q->wire != q->size) {
        buf_puts(&b, S(" ("));
        size_text(&b, (i64)q->wire);
        buf_printf(&b, " %s)", tr("on the way"));
    }
    buf_putc(&b, 0);
    irow_lines(&v->right, arena_printf(&v->rows, tr("Size: %s\n"), b.p), true);
    buf_free(&b);
    headers_part(v, "Asked for by", q->stack);
    headers_part(v, "Response headers", q->got);
    headers_part(v, "Request headers", q->sent);
    if (q->posted) {
        irow_text(irow_add(&v->right, IR_HEAD, NULL, 0), S("Sent"), INK_TEXT);
        irow_lines(&v->right, str_c(q->posted), false);
    }
}

static const struct {
    const char* name;
    f32 wide, from;
    int align;
} columns[] = {{"Status", 52, 0, TX_RIGHT},
               {"Asked for by", 130, 700, TX_FADE},
               {"Size", 72, 380, TX_RIGHT},
               {"Time", 72, 380, TX_RIGHT}};

#define LINE_WIDE 170.f
#define LINE_FROM 560.f

/**
 * Draw the columns of a request.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param r (const IRow*) its runs are the name and the columns
 * @param q (Rect) the row
 * @param narrow (bool) only its name and status
 * @return (void)
 */
static void paint_columns(Canvas* c, const Theme* t, const IRow* r, Rect q, bool narrow) {
    f32 end = q.x + q.w - PAD;
    if (!narrow && q.w >= LINE_FROM)
        end -= LINE_WIDE + 14;
    for (int i = (int)ARRAY_LEN(columns) - 1; i >= 0; i--) {
        if (narrow ? i > 0 : q.w < columns[i].from)
            continue;
        ui_text(c, (Rect){end - columns[i].wide, q.y, columns[i].wide, q.h}, r->run[i + 1].s,
                T_NOTE, inspect_ink(t, r->run[i + 1].tone), columns[i].align);
        end -= columns[i].wide + 14;
    }
    ui_text(c, (Rect){q.x + PAD, q.y, end - q.x - PAD, q.h}, r->run[0].s, T_NOTE,
            inspect_ink(t, r->run[0].tone), TX_FADE);
}

/**
 * Draw when a request was waited for and when its answer came.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param n (const NetPane*)
 * @param r (const IReq*)
 * @param q (Rect) the row
 * @return (void)
 */
static void paint_line(Canvas* c, const Theme* t, const NetPane* n, const IReq* r, Rect q) {
    const f64 all = MAX(n->to - n->from, 0.001);
    const Rect at = {q.x + q.w - PAD - LINE_WIDE, q.y + q.h / 2 - 3.5f, LINE_WIDE, 7};
    const f64 end = r->ended > 0 ? r->ended : n->to, got = r->answered > 0 ? r->answered : end;
    const f32 x    = at.x + (f32)((r->began - n->from) / all) * at.w,
              mid  = at.x + (f32)((MIN(got, end) - n->from) / all) * at.w,
              last = at.x + (f32)((end - n->from) / all) * at.w;
    const Color k  = r->error ? t->bad : t->accent;
    ui_rrect(c, (Rect){x, at.y, MAX(last - x, 2), at.h}, 2, col_a(k, .32f));
    if (r->answered > 0)
        ui_rrect(c, (Rect){MIN(mid, at.x + at.w - 2), at.y, MAX(last - mid, 2), at.h}, 2, k);
}

/**
 * Draw the names of the columns.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (const Inspect*)
 * @return (void)
 */
static void paint_names(Canvas* c, const Theme* t, const Inspect* v) {
    const Rect q = {v->left.r.x, v->left.r.y - 24, v->left.r.w, 24};
    IRow r       = {.nruns = 5, .run = {{.s = S("Name"), .tone = INK_DIM}}};
    for (size_t i = 0; i < ARRAY_LEN(columns); i++)
        r.run[i + 1] = (IRun){.s = str_c(columns[i].name), .tone = INK_DIM};
    paint_columns(c, t, &r, q, false);
    const NetPane* n = v->own[INSPECT_NETWORK];
    if (!n || q.w < LINE_FROM || !(n->to > n->from))
        return;
    char z[32];
    snprintf(z, sizeof z, tr("%.0f ms"), (n->to - n->from) * 1000);
    ui_text(c, (Rect){q.x + q.w - PAD - LINE_WIDE, q.y, LINE_WIDE, q.h}, str_c(z), T_NOTE, t->dim,
            TX_RIGHT);
}

/**
 * Tell whether the address of a request is blocked.
 * @param v (const Inspect*)
 * @param r (const IReq*)
 * @return (int) its place in the list, or -1
 */
static int blocked_at(const Inspect* v, const IReq* r) {
    const NetPane* n = v->own[INSPECT_NETWORK];
    for (size_t i = 0; n && i < n->blocked.n; i++)
        if (!strcmp(n->blocked.p[i], r->url))
            return (int)i;
    return -1;
}

/**
 * InspectPanel.tools: kinds and switches above the list, and views of the chosen request.
 * @param v (const Inspect*)
 * @param out (ITool*)
 * @return (int)
 */
static int tools(const Inspect* v, ITool* out) {
    static const NetPane none;
    const NetPane* o = v->own[INSPECT_NETWORK] ? v->own[INSPECT_NETWORK] : &none;
    int n            = 0;
    if (v->req) {
        const bool body   = v->sub[INSPECT_NETWORK] == 1;
        const bool socket = !strcmp(v->req->type, "websocket");
        out[n++]          = (ITool){.name = "Back", .hint = "Back to the whole list", .id = BACK};
        out[n++]          = (ITool){.name = "Headers", .id = HEADERS, .on = !body};
        out[n++] = (ITool){.name = socket ? "Messages" : "Response", .id = RESPONSE, .on = body};
        out[n++] = (ITool){.name = "Copy", .hint = "Copy as a command for curl", .id = COPY};
        out[n++] = (ITool){.name = blocked_at(v, v->req) >= 0 ? "Unblock" : "Block",
                           .hint = "The page does not get this address while the tools are open",
                           .id   = BLOCK};
        return n;
    }
    for (int i = 0; i < (int)ARRAY_LEN(kinds); i++)
        out[n++] =
            (ITool){.name = kinds[i].name, .id = KIND_ALL + i, .on = o->kind == i, .left = true};
    out[n++] = (ITool){.name = "Keep",
                       .hint = "Keep the list when another page is loaded",
                       .id   = KEEP,
                       .on   = o->keep,
                       .left = true};
    out[n++] = (ITool){.name = "No cache",
                       .hint = "Ask servers for everything anew",
                       .id   = FRESH,
                       .on   = o->fresh,
                       .left = true};
    out[n++] = (ITool){.name = speeds[o->speed].name,
                       .hint = "How fast the network of this page is",
                       .id   = SPEED,
                       .on   = o->speed > 0,
                       .left = true};
    if (o->blocked.n)
        out[n++] = (ITool){.name = "Blocked",
                           .hint = "Addresses that the page does not get",
                           .id   = BLOCKED,
                           .on   = true,
                           .left = true};
    if (v->reqs.n)
        out[n++] = (ITool){.name = "Save\xE2\x80\xA6",
                           .hint = "Save the list as an HTTP archive (HAR)",
                           .id   = SAVE,
                           .left = true};
    return n;
}

/**
 * Open a menu below a button of the panel.
 * @param w (Win*)
 * @param v (const Inspect*)
 * @param tool (int) ITool.id
 * @param items (const MenuItem*)
 * @param n (int)
 * @return (int) what was chosen; 0: nothing, or the tools have gone
 */
static int menu(Win* w, const Inspect* v, int tool, const MenuItem* items, int n) {
    Rect r = {0};
    for (int i = 0; i < v->ntools; i++)
        if (v->tools[i].id == tool)
            r = v->ctl[IN_TOOL + i];
    const int id = plat_menu(w, inspect_x(w, r.x), r.y + r.h + 2, items, n);
    return inspect_of(w) == v ? MAX(id, 0) : 0;
}

/**
 * Tell the page which addresses it does not get.
 * @param v (Inspect*)
 * @return (void)
 */
static void say_blocked(Inspect* v) {
    const NetPane* n = own(v);
    Buf b            = {0};
    for (size_t i = 0; i < n->blocked.n; i++)
        dev_put(&b, "%r%z", i ? S(",") : S(""), n->blocked.p[i]);
    inspect_ask(v, "Network.setBlockedURLs", "{'urls':[%r]}", buf_str(&b));
    buf_free(&b);
}

/**
 * Block the address of the chosen request, or let it through again.
 * @param v (Inspect*)
 * @return (void)
 */
static void block(Inspect* v) {
    NetPane* n   = own(v);
    const int at = blocked_at(v, v->req);
    if (at >= 0) {
        free(n->blocked.p[at]);
        vec_remove(&n->blocked, (size_t)at);
    } else
        vec_push(&n->blocked, str_dupz(str_c(v->req->url)));
    say_blocked(v);
}

/**
 * Show what is blocked; what is chosen is let through again.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void unblock(Win* w, Inspect* v) {
    enum { SHOWN = 20 };

    NetPane* n = own(v);
    MenuItem items[SHOWN + 1];
    int k = 0;
    for (size_t i = 0; i < n->blocked.n && k < SHOWN; i++, k++)
        items[k] = (MenuItem){.title = n->blocked.p[i], .id = k + 1, .checked = true};
    items[k++]   = (MenuItem){.title = "Unblock all", .id = SHOWN + 1};
    const int id = menu(w, v, BLOCKED, items, k);
    if (!id)
        return;
    for (size_t i = n->blocked.n; i-- > 0;)
        if (id == SHOWN + 1 || (int)i == id - 1) {
            free(n->blocked.p[i]);
            vec_remove(&n->blocked, i);
        }
    say_blocked(v);
}

/**
 * Choose how fast the network is.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void choose_speed(Win* w, Inspect* v) {
    MenuItem items[ARRAY_LEN(speeds)];
    for (int i = 0; i < (int)ARRAY_LEN(speeds); i++)
        items[i] = (MenuItem){.title = speeds[i].name, .id = i + 1, .checked = i == own(v)->speed};
    const int id = menu(w, v, SPEED, items, (int)ARRAY_LEN(speeds));
    if (!id)
        return;
    own(v)->speed = id - 1;
    inspect_ask(v, "Network.emulateNetworkConditions",
                "{'offline':%b,'latency':%d,'downloadThroughput':%d,'uploadThroughput':%d}",
                speeds[id - 1].none, speeds[id - 1].delay, speeds[id - 1].down, speeds[id - 1].up);
}

/**
 * Append the answer to a request as members of a content in an archive.
 * @param ud (void*) Inspect
 * @param r (const IReq*)
 * @param out (Buf*)
 * @return (void)
 */
static void put_answer(void* ud, const IReq* r, Buf* out) {
    const Json* a = r->ended > 0 && strcmp(r->type, "websocket") != 0
                        ? inspect_ask(ud, "Network.getResponseBody", "{'requestId':%z}", r->id)
                        : NULL;
    if (!a)
        return;
    dev_put(out, ",'text':%s", json_text(a, "body"));
    if (json_true(a, "base64Encoded"))
        buf_puts(out, S(",\"encoding\":\"base64\""));
}

/**
 * Save the requests on show as an archive.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void save(Win* w, Inspect* v) {
    static const MenuItem items[] = {
        {.title = "Save without cookies, sign-ins and contents", .id = 1},
        {.title = "Save everything: whoever has the file can act as you", .id = 2}};
    VEC(IReq*) l = {0};
    Buf path = {0}, b = {0};
    const int how = menu(w, v, SAVE, items, 2);
    if (!how || !plat_save_panel(w, "network.har", &path) || inspect_of(w) != v) {
        buf_free(&path);
        return;
    }
    for (size_t i = 0; i < v->reqs.n; i++)
        if (is_wanted(v, v->reqs.p[i]))
            vec_push(&l, v->reqs.p[i]);
    inspect_put_har(l.p, l.n, how == 2, how == 2 ? put_answer : NULL, v, &b);
    buf_putc(&path, 0);
    win_toast(w,
              tr(!file_write(path.p, buf_str(&b)) ? "The file could not be written"
                 : how == 2 ? "Saved with cookies and sign-ins. Give it to nobody you do not trust"
                            : "Saved without cookies, sign-ins and contents"),
              0);
    vec_free(&l);
    buf_free(&b);
    buf_free(&path);
}

/**
 * Copy the chosen request as a command for curl, or its address.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void copy_request(Win* w, Inspect* v) {
    static const MenuItem items[] = {
        {.title = "Copy for curl, without cookies and sign-ins", .id = 1},
        {.title = "Copy for curl with everything: it can act as you", .id = 2},
        {.title = "Copy address", .id = 3}};
    Buf b         = {0};
    const int how = menu(w, v, COPY, items, 3);
    if (!how || !v->req)
        return;
    if (how == 3)
        buf_puts(&b, str_c(v->req->url));
    else
        inspect_put_curl(v->req, how == 2, &b);
    plat_clip_write(buf_str(&b));
    win_toast(w,
              tr(how == 1   ? "Copied without cookies and sign-ins"
                 : how == 2 ? "Copied with cookies and sign-ins. Paste it only where you trust"
                            : "Copied"),
              0);
    buf_free(&b);
}

/**
 * InspectPanel.act.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param id (int)
 * @return (void)
 */
static void act(Win* w, Inspect* v, int id) {
    NetPane* n = own(v);
    if (id < HEADERS)
        n->kind = id - KIND_ALL;
    else if (id == BACK)
        show_req(v, NULL);
    else if (id == HEADERS || id == RESPONSE) {
        if (v->sub[INSPECT_NETWORK] == (id == RESPONSE))
            show_req(v, NULL);
        v->sub[INSPECT_NETWORK] = id == RESPONSE;
    } else if (id == COPY)
        copy_request(w, v);
    else if (id == BLOCK)
        block(v);
    else if (id == KEEP)
        n->keep = !n->keep;
    else if (id == FRESH) {
        n->fresh = !n->fresh;
        inspect_ask(v, "Network.setCacheDisabled", "{'cacheDisabled':%b}", n->fresh);
    } else if (id == SPEED)
        choose_speed(w, v);
    else if (id == SAVE)
        save(w, v);
    else if (id == BLOCKED)
        unblock(w, v);
}

/**
 * InspectPanel.place: all of it is the list until a request is chosen.
 * @param v (Inspect*)
 * @param r (Rect)
 * @return (void)
 */
static void place(Inspect* v, Rect r) {
    const f32 left = roundf(r.w * .36f), high = roundf(r.h * .4f);
    if (v->req && inspect_tall(v)) {
        v->left.r  = (Rect){r.x, r.y, r.w, high};
        v->right.r = (Rect){r.x, r.y + high, r.w, r.h - high};
    } else if (v->req) {
        v->left.r  = (Rect){r.x, r.y, left, r.h};
        v->right.r = (Rect){r.x + left, r.y, r.w - left, r.h};
    } else
        v->left.r = r;
}

/**
 * InspectPanel.look: get the body that is wanted.
 * @param v (Inspect*)
 * @return (void)
 */
static void look(Inspect* v) {
    if (!v->req || v->sub[INSPECT_NETWORK] != 1 || v->body || !(v->req->ended > 0) ||
        !strcmp(v->req->type, "websocket") || !strcmp(v->req->type, "webtransport"))
        return;
    const Json* r = inspect_want(v, "Network.getResponseBody", "{'requestId':%z}", v->req->id);
    if (!r && v->late)
        return;
    const Str text = !r                              ? S("The response is not there any more")
                     : json_true(r, "base64Encoded") ? S("This response is not text")
                                                     : json_text(r, "body");
    v->body        = str_dupz(tr_text(text));
    v->stale       = true;
}

/**
 * InspectPanel.rows.
 * @param v (Inspect*)
 * @return (void)
 */
static void rows(Inspect* v) {
    request_rows(v);
    detail_rows(v);
}

/**
 * InspectPanel.paint: the names of the columns.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (Inspect*)
 * @return (void)
 */
static void paint(Win* w, Canvas* c, const Theme* t, Inspect* v) {
    UNUSED(w);
    if (!v->req)
        paint_names(c, t, v);
}

/**
 * InspectPanel.paint_row.
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (const Inspect*)
 * @param r (const IRow*)
 * @param q (Rect)
 * @return (bool)
 */
static bool paint_row(Canvas* c, const Theme* t, const Inspect* v, const IRow* r, Rect q) {
    if (r->kind != IR_OWN)
        return false;
    paint_columns(c, t, r, q, v->req != NULL);
    if (!v->req && q.w >= LINE_FROM && v->own[INSPECT_NETWORK])
        paint_line(c, t, v->own[INSPECT_NETWORK], r->at, q);
    return true;
}

/**
 * InspectPanel.row.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param r (IRow)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
static void row(Win* w, Inspect* v, IRow r, IPart on, int clicks) {
    UNUSED(on);
    UNUSED(w);
    UNUSED(clicks);
    show_req(v, r.at);
}

/**
 * InspectPanel.end.
 * @param v (Inspect*)
 * @return (void)
 */
static void end(Inspect* v) {
    NetPane* n = own(v);
    reqs_drop(v);
    vec_free(&v->reqs);
    free(v->body);
    for (size_t i = 0; i < n->blocked.n; i++)
        free(n->blocked.p[i]);
    vec_free(&n->blocked);
    free(n);
    v->own[INSPECT_NETWORK] = NULL;
}

const InspectPanel inspect_network = {.name      = "Network",
                                      .find      = "Filter",
                                      .clear     = reqs_drop,
                                      .tools     = tools,
                                      .act       = act,
                                      .place     = place,
                                      .heads     = 24,
                                      .look      = look,
                                      .rows      = rows,
                                      .paint     = paint,
                                      .paint_row = paint_row,
                                      .row       = row,
                                      .event     = on_network,
                                      .end       = end};
