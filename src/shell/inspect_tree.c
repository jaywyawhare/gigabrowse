#include "inspect.h"
#include "inspect_style.h"
#include "kit.h"
#include "words.h"
#include <stdlib.h>

enum { KIDS_MAX = 1000, STATES = IVIEW__N, CLASSES, STOPS };

/**
 * Free a node with all below it.
 * @param v (Inspect*)
 * @param n (INode*) out of the tree
 * @return (void)
 */
static void node_drop(Inspect* v, INode* n) {
    for (INode *c = n->first, *next; c; c = next) {
        next = c->next;
        node_drop(v, c);
    }
    map_del(&v->nodes, (Str){(const char*)&n->id, sizeof n->id});
    if (v->chosen == n)
        v->chosen = NULL;
    free(n->name);
    free(n->text);
    for (size_t i = 0; i < n->attrs.n; i++)
        free(n->attrs.p[i]);
    vec_free(&n->attrs);
    free(n);
}

/**
 * Find a node by its number.
 * @param v (Inspect*)
 * @param id (int)
 * @return (INode*) or NULL
 */
static INode* node_by(Inspect* v, int id) {
    return map_get(&v->nodes, (Str){(const char*)&id, sizeof id});
}

/**
 * Take a node out of its parent.
 * @param n (INode*)
 * @return (void)
 */
static void unlink_node(INode* n) {
    if (n->prev)
        n->prev->next = n->next;
    else if (n->up)
        n->up->first = n->next;
    if (n->next)
        n->next->prev = n->prev;
    else if (n->up)
        n->up->last = n->prev;
    n->up = n->prev = n->next = NULL;
}

/**
 * Put a node into a parent behind a sibling.
 * @param up (INode*)
 * @param prev (INode*) NULL: as the first
 * @param n (INode*)
 * @return (void)
 */
static void link_node(INode* up, INode* prev, INode* n) {
    n->up   = up;
    n->prev = prev;
    n->next = prev ? prev->next : up->first;
    if (n->next)
        n->next->prev = n;
    else
        up->last = n;
    if (prev)
        prev->next = n;
    else
        up->first = n;
}

/**
 * Change an attribute that a node has, or give it one.
 * @param n (INode*)
 * @param name (Str)
 * @param value (Str)
 * @return (void)
 */
static void set_attr(INode* n, Str name, Str value) {
    size_t i = 0;
    while (i < n->attrs.n && !str_eq(name, str_c(n->attrs.p[i])))
        i += 2;
    if (i == n->attrs.n) {
        vec_push(&n->attrs, str_dupz(name));
        vec_push(&n->attrs, NULL);
    }
    set_z(&n->attrs.p[i + 1], value);
}

/**
 * Take an attribute from a node.
 * @param n (INode*)
 * @param name (Str)
 * @return (void)
 */
static void drop_attr(INode* n, Str name) {
    for (size_t i = 0; i < n->attrs.n; i += 2)
        if (str_eq(name, str_c(n->attrs.p[i])))
            for (int k = 0; k < 2; k++) {
                free(n->attrs.p[i]);
                vec_remove(&n->attrs, i);
            }
}

static void add_kids(Inspect* v, INode* up, const Json* list);

/**
 * Make a node of the tree from the message about it.
 * @param v (Inspect*)
 * @param j (const Json*) a Node
 * @return (INode*) in no parent yet
 */
static INode* node_make(Inspect* v, const Json* j) {
    const int id = (int)json_num(j, "nodeId", 0);
    INode* was   = node_by(v, id);
    if (was) {
        unlink_node(was);
        node_drop(v, was);
    }
    INode* n      = xcalloc(1, sizeof *n);
    Str low       = json_text(j, "localName");
    *n            = (INode){.id    = id,
                            .type  = (int)json_num(j, "nodeType", 0),
                            .nkids = (int)json_num(j, "childNodeCount", 0),
                            .name  = str_dupz(low.n ? low : json_text(j, "nodeName")),
                            .text  = inspect_copy(j, "nodeValue")};
    const Json* a = json_get(j, "attributes");
    for (const Json* e = a ? a->child : NULL; e && e->next; e = e->next->next)
        set_attr(n, e->text, e->next->text);
    map_set(&v->nodes, (Str){(const char*)&n->id, sizeof n->id}, n);
    const Json *inner = json_get(j, "contentDocument"), *shadow = json_get(j, "shadowRoots");
    if (inner) {
        link_node(n, n->last, node_make(v, inner));
        n->nkids++;
    }
    for (const Json* e = shadow ? shadow->child : NULL; e; e = e->next, n->nkids++)
        link_node(n, n->last, node_make(v, e));
    if (json_get(j, "children"))
        add_kids(v, n, json_get(j, "children"));
    n->known |= !json_num(j, "childNodeCount", 0);
    return n;
}

/**
 * Add the children of a node that a message lists.
 * @param v (Inspect*)
 * @param up (INode*)
 * @param list (const Json*)
 * @return (void)
 */
static void add_kids(Inspect* v, INode* up, const Json* list) {
    int n        = 0;
    const int id = up->id;
    for (const Json* e = list ? list->child : NULL; e && n < KIDS_MAX; e = e->next, n++) {
        INode* made = node_make(v, e);
        if (node_by(v, id) != up) {
            node_drop(v, made);
            return;
        }
        link_node(up, up->last, made);
    }
    up->known = true;
}

/**
 * Add a node that has come into the page.
 * @param v (Inspect*)
 * @param parent (int)
 * @param before (int) the node before it, or 0
 * @param j (const Json*)
 * @return (void)
 */
static void add_kid(Inspect* v, int parent, int before, const Json* j) {
    INode* made = node_make(v, j);
    INode *up = node_by(v, parent), *prev = node_by(v, before);
    if (up)
        up->nkids++;
    if (up && (!before || (prev && prev->up == up)))
        link_node(up, prev, made);
    else
        node_drop(v, made);
}

/**
 * Forget the tree.
 * @param v (Inspect*)
 * @return (void)
 */
static void tree_drop(Inspect* v) {
    if (v->root)
        node_drop(v, v->root);
    v->root = v->chosen = NULL;
    map_free(&v->nodes);
    v->styles.n = v->computed.n = 0;
}

/**
 * Open or shut a node of the tree.
 * @param v (Inspect*)
 * @param n (INode*)
 * @param open (bool)
 * @return (void)
 */
void inspect_open_node(Inspect* v, INode* n, bool open) {
    const int id = n->id;
    if (open && !n->known)
        inspect_ask(v, "DOM.requestChildNodes", "{'nodeId':%d}", id);
    n = node_by(v, id);
    if (n)
        n->open = open;
    v->stale = true;
}

/**
 * Another node is chosen: classes that were switched off are about the one before.
 * @param v (Inspect*)
 * @return (void)
 */
static void forget_switches(Inspect* v) {
    while (v->dropped.n)
        free(vec_pop(&v->dropped));
}

/**
 * Choose a node: its styles are shown, and it is $0 in the console.
 * @param v (Inspect*)
 * @param n (INode*) or NULL
 * @return (void)
 */
void inspect_choose(Inspect* v, INode* n) {
    if (n != v->chosen)
        forget_switches(v);
    v->chosen  = n;
    v->restyle = v->stale = true;
    set_z(&v->editing, S(""));
    v->right.scroll = 0;
    if (v->field == IF_EDIT)
        v->field = IF_NONE;
    if (n)
        inspect_ask(v, "DOM.setInspectedNode", "{'nodeId':%d}", n->id);
}

/**
 * Open the tree down to a node and choose it.
 * @param v (Inspect*)
 * @param node (int)
 * @return (void)
 */
void inspect_reveal(Inspect* v, int node) {
    v->side = 0;
    int way[512], n = 0;
    for (int id = node; id && n < 512;) {
        way[n++] = id;
        if (node_by(v, id))
            break;
        const Json* r = inspect_ask(v, "DOM.describeNode", "{'nodeId':%d,'depth':0}", id);
        id            = (int)json_num(json_get(r, "node"), "parentId", 0);
    }
    while (n-- > 0) {
        INode* e = node_by(v, way[n]);
        if (e && n)
            inspect_open_node(v, e, true);
    }
    INode* e = node_by(v, node);
    if (e && e->type == NODE_TEXT && e->up && e->up->first == e && e->up->last == e)
        e = e->up;
    for (INode* up = e ? e->up : NULL; up; up = up->up)
        up->open = true;
    if (!e)
        return;
    inspect_choose(v, e);
    v->left.sel = -2;
}

/**
 * Go to the next node that has the text of the field in it, or that a selector there is about.
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_find(Inspect* v) {
    const Str what = buf_str(&v->filter.text);
    const bool on  = v->sought && str_eq(str_c(v->sought), what);
    const Json* r  = what.n ? inspect_ask(v, "DOM.performSearch", "{'query':%s}", what) : NULL;
    set_z(&v->sought, what);
    v->finds = (int)json_num(r, "resultCount", 0);
    v->find  = on && v->finds ? (v->find + 1) % v->finds : 0;
    v->stale = true;
    if (!v->finds)
        return;
    char* const id = str_dupz(json_text(r, "searchId"));
    r = inspect_ask(v, "DOM.getSearchResults", "{'searchId':%z,'fromIndex':%d,'toIndex':%d}", id,
                    v->find, v->find + 1);
    const Json* ids = json_get(r, "nodeIds");
    const int node  = ids && ids->child ? (int)ids->child->number : 0;
    inspect_ask(v, "DOM.discardSearchResults", "{'searchId':%z}", id);
    free(id);
    if (node)
        inspect_reveal(v, node);
}

/**
 * Read the document again: there is another one.
 * @param v (Inspect*)
 * @return (void)
 */
void inspect_document(Inspect* v) {
    v->wants      = false;
    const Json* r = inspect_want(v, "DOM.getDocument", "{'depth':3}");
    if (!r) {
        v->wants = app.in_page > 0;
        return;
    }
    tree_drop(v);
    v->root       = node_make(v, json_get(r, "root"));
    v->root->open = true;
    v->stale      = true;
    INode* body   = NULL;
    for (INode* e = v->root->first; e; e = e->next)
        if (e->type == NODE_ELEMENT) {
            e->open = true;
            for (INode* c = e->first; c; c = c->next)
                if (!strcmp(c->name, "body"))
                    body = c;
        }
    if (!body)
        return;
    const int id = body->id;
    inspect_open_node(v, body, true);
    inspect_choose(v, node_by(v, id));
}

/**
 * Follow a change of the document.
 * @param v (Inspect*)
 * @param method (Str)
 * @param p (const Json*)
 * @return (void)
 */
static void on_dom(Inspect* v, Str method, const Json* p) {
    if (!str_starts(method, S("DOM.")))
        return;
    const Str what = str_sub(method, 4, method.n);
    INode* n       = node_by(v, (int)json_num(p, "nodeId", 0));
    if (str_eq(what, S("documentUpdated"))) {
        tree_drop(v);
        v->wants = true;
    } else if (str_eq(what, S("setChildNodes"))) {
        INode* up = node_by(v, (int)json_num(p, "parentId", 0));
        if (up)
            add_kids(v, up, json_get(p, "nodes"));
    } else if (str_eq(what, S("childNodeInserted"))) {
        const int parent = (int)json_num(p, "parentNodeId", 0);
        if (node_by(v, parent))
            add_kid(v, parent, (int)json_num(p, "previousNodeId", 0), json_get(p, "node"));
    } else if (str_eq(what, S("childNodeRemoved")) && n) {
        if (n->up)
            n->up->nkids--;
        unlink_node(n);
        node_drop(v, n);
    } else if (str_eq(what, S("childNodeCountUpdated")) && n) {
        n->nkids = (int)json_num(p, "childNodeCount", 0);
        n->known &= n->nkids == 0;
    } else if (str_eq(what, S("characterDataModified")) && n)
        set_z(&n->text, json_text(p, "characterData"));
    else if (str_starts(what, S("attribute")) && n) {
        if (str_eq(what, S("attributeModified")))
            set_attr(n, json_text(p, "name"), json_text(p, "value"));
        else
            drop_attr(n, json_text(p, "name"));
        v->restyle |= n == v->chosen;
    }
    v->stale = true;
}

/**
 * Write a node into its line.
 * @param a (Arena*)
 * @param r (IRow*)
 * @param n (const INode*)
 * @param only (const INode*) the short text that is all there is in it, or NULL
 * @return (void)
 */
static void node_runs(Arena* a, IRow* r, const INode* n, const INode* only) {
    if (n->type == NODE_TEXT)
        irow_text(r, itext_line(a, str_c(n->text)), INK_TEXT);
    else if (n->type == NODE_COMMENT)
        irow_text(r,
                  arena_printf(a, "<!-- " STR_FMT " -->", STR_ARG(itext_line(a, str_c(n->text)))),
                  INK_DIM);
    else if (n->type == NODE_DOCTYPE)
        irow_text(r, S("<!doctype html>"), INK_DIM);
    else if (n->type == NODE_ELEMENT) {
        Buf b = {0};
        for (size_t i = 0; i + 1 < n->attrs.n; i += 2)
            buf_printf(&b, *str_c(n->attrs.p[i + 1]).p ? " %s=\"%s\"" : " %s", n->attrs.p[i],
                       n->attrs.p[i + 1]);
        irow_text(r, arena_printf(a, "<%s", n->name), INK_NAME);
        irow_text(r, arena_str(a, itext_line(a, buf_str(&b)).n ? buf_str(&b) : S("")), INK_DIM);
        irow_text(r, S(">"), INK_NAME);
        if (only)
            irow_text(r, itext_line(a, str_c(only->text)), INK_TEXT);
        buf_free(&b);
    } else
        irow_text(r, str_c(n->type == NODE_DOCUMENT ? "#document" : "#shadow-root"), INK_DIM);
}

/**
 * Append the line of a node of the tree.
 * @param v (Inspect*)
 * @param n (INode*)
 * @param depth (int)
 * @return (void)
 */
static void node_row(Inspect* v, INode* n, int depth) {
    if (n->type == NODE_TEXT && !str_trim(str_c(n->text)).n)
        return;
    Arena* a         = &v->rows;
    IRow* r          = irow_add(&v->left, IR_NODE, n, depth);
    const INode* one = n->first && n->first == n->last ? n->first : NULL;
    const bool only  = one && one->type == NODE_TEXT && one->text && strlen(one->text) < 80;
    if (v->chosen == n)
        v->left.sel =
            v->left.sel == -2 ? -3 - (int)(v->left.rows.n - 1) : (int)(v->left.rows.n - 1);
    node_runs(a, r, n, only ? one : NULL);
    if (n->nkids && !only)
        r->fold = n->open;
    if (n->forced)
        r->end = S("forced");
    if (n->open && !only)
        for (INode* c = n->first; c && depth < 500; c = c->next)
            node_row(v, c, depth + 1);
}

/**
 * Open the field with the attributes of the chosen element, or its text.
 * @param w (Win*)
 * @param v (Inspect*)
 * @return (void)
 */
static void edit_node(Win* w, Inspect* v) {
    const INode* n = v->chosen;
    Buf b          = {0};
    if (!n || (n->type != NODE_ELEMENT && n->type != NODE_TEXT))
        return;
    if (n->type == NODE_TEXT)
        buf_puts(&b, str_c(n->text));
    for (size_t i = 0; i + 1 < n->attrs.n; i += 2)
        buf_printf(&b, "%s%s=\"%s\"", b.n ? " " : "", n->attrs.p[i], n->attrs.p[i + 1]);
    inspect_edit_text(w, v, "attributes", buf_str(&b), true);
    buf_free(&b);
}

/**
 * InspectPanel.edit: go through the tree with the arrow keys.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param cmd (Str)
 * @return (bool)
 */
static bool tree_edit(Win* w, Inspect* v, Str cmd) {
    if (v->side)
        return false;
    const int by = str_eq(cmd, S("moveUp")) ? -1 : str_eq(cmd, S("moveDown")) ? 1 : 0;
    INode* n     = v->chosen;
    if (by) {
        const int i = CLAMP(v->left.sel + by, 0, (int)v->left.rows.n - 1);
        if (v->left.rows.n && v->left.rows.p[i].kind == IR_NODE) {
            inspect_choose(v, v->left.rows.p[i].at);
            v->left.sel = -2;
        }
    } else if (n && str_eq(cmd, S("moveRight")))
        inspect_open_node(v, n, true);
    else if (n && str_eq(cmd, S("moveLeft"))) {
        if (n->open && n->nkids)
            inspect_open_node(v, n, false);
        else if (n->up && n->up != v->root) {
            inspect_choose(v, n->up);
            v->left.sel = -2;
        }
    } else if (n && str_eq(cmd, S("insertNewline")))
        edit_node(w, v);
    else if (n && str_starts(cmd, S("delete")))
        inspect_ask(v, "DOM.removeNode", "{'nodeId':%d}", n->id);
    return true;
}

/**
 * InspectPanel.tools: the views of the chosen node, and switches for some of them.
 * @param v (const Inspect*)
 * @param out (ITool*)
 * @return (int)
 */
static int tools(const Inspect* v, ITool* out) {
    static const char* const views[] = {"Styles", "Computed", "Box", "Listeners", "Access"};
    const int view                   = v->sub[INSPECT_ELEMENTS];
    int n                            = 0;
    for (int i = 0; i < IVIEW__N; i++)
        out[n++] = (ITool){.name = views[i], .id = i, .on = i == view};
    if (view == IVIEW_STYLES) {
        out[n++] = (ITool){":hover", "Force states such as :hover", STATES, v->states, false};
        out[n++] = (ITool){".class", "Switch classes on and off", CLASSES, v->classes, false};
    } else if (view == IVIEW_ACCESS)
        out[n++] = (ITool){"Order of Tab", "Show the stops of the Tab key in the page", STOPS,
                           v->stops, false};
    return n;
}

/**
 * InspectPanel.point: point out in the page what the pointer is on in the tree.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param r (const IRow*) or NULL
 * @return (void)
 */
static void point(Win* w, Inspect* v, const IRow* r) {
    int node = r && r->kind == IR_NODE ? ((const INode*)r->at)->id : 0;
    if (!node && v->sub[INSPECT_ELEMENTS] == IVIEW_BOX && v->chosen)
        node = v->chosen->id;
    UNUSED(w);
    const Win* page = inspect_page_win(v);
    if (node == v->shown || (page && dev_overlay_covers(page)))
        return;
    v->shown = node;
    if (node)
        inspect_ask(v, "Overlay.highlightNode", "{'nodeId':%d}", node);
    else
        inspect_ask(v, "Overlay.hideHighlight", "{}");
}

/**
 * InspectPanel.act.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param id (int)
 * @return (void)
 */
static void act(Win* w, Inspect* v, int id) {
    v->restyle = true;
    if (id == STATES)
        v->states = !v->states;
    else if (id == CLASSES)
        v->classes = !v->classes;
    else if (id == STOPS)
        ifacts_stops(v, !v->stops);
    else {
        v->sub[INSPECT_ELEMENTS] = id;
        point(w, v, NULL);
        if (v->stops && id != IVIEW_ACCESS)
            ifacts_stops(v, false);
    }
}

/**
 * InspectPanel.place.
 * @param v (Inspect*)
 * @param r (Rect)
 * @return (void)
 */
static void place(Inspect* v, Rect r) {
    const f32 left = roundf(r.w - CLAMP(r.w * .42f, MIN(r.w * .6f, 330), 560)),
              high = roundf(r.h * .5f);
    if (inspect_tall(v)) {
        v->left.r  = (Rect){r.x, r.y, r.w, high};
        v->right.r = (Rect){r.x, r.y + high, r.w, r.h - high};
        return;
    }
    v->left.r  = (Rect){r.x, r.y, left, r.h};
    v->right.r = (Rect){r.x + left, r.y, r.w - left, r.h};
}

/**
 * InspectPanel.shown.
 * @param v (Inspect*)
 * @return (void)
 */
static void shown(Inspect* v) {
    v->restyle = true;
    inspect_know_sheets(v);
}

/**
 * InspectPanel.look.
 * @param v (Inspect*)
 * @return (void)
 */
static void look(Inspect* v) {
    if (v->wants)
        inspect_document(v);
    inspect_know_sheets(v);
    if (!v->restyle)
        return;
    if (v->sub[INSPECT_ELEMENTS] <= IVIEW_COMPUTED)
        istyle_look(v);
    else
        ifacts_look(v);
}

/**
 * InspectPanel.rows.
 * @param v (Inspect*)
 * @return (void)
 */
static void rows(Inspect* v) {
    for (INode* c = v->root ? v->root->first : NULL; c; c = c->next)
        node_row(v, c, 0);
    if (!v->left.rows.n)
        irow_note(&v->left, v->frames.n ? "The page stands still" : "Reading the page", INK_DIM);
    if (v->sub[INSPECT_ELEMENTS] <= IVIEW_COMPUTED)
        istyle_rows(v);
    else
        ifacts_rows(v);
}

/**
 * InspectPanel.paint.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param t (const Theme*)
 * @param v (Inspect*)
 * @return (void)
 */
static void paint(Win* w, Canvas* c, const Theme* t, Inspect* v) {
    if (v->sub[INSPECT_ELEMENTS] == IVIEW_BOX)
        ifacts_paint(w, c, t, v);
}

/**
 * InspectPanel.row: a node, whose triangle opens it, or a line of its styles.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param r (IRow)
 * @param on (IPart)
 * @param clicks (int)
 * @return (void)
 */
static void row(Win* w, Inspect* v, IRow r, IPart on, int clicks) {
    if (r.kind != IR_NODE) {
        if (v->sub[INSPECT_ELEMENTS] == IVIEW_STYLES)
            istyle_press(w, v, &r, on, clicks);
        else
            ifacts_press(v, &r);
        return;
    }
    if (on == ION_FOLD) {
        inspect_open_node(v, r.at, !r.fold);
        return;
    }
    inspect_choose(v, r.at);
    if (clicks == 2)
        edit_node(w, v);
}

/**
 * InspectPanel.done: make the change that was typed.
 * @param w (Win*)
 * @param v (Inspect*)
 * @param text (Str)
 * @return (bool) false: something is wrong with it
 */
static bool done(Win* w, Inspect* v, Str text) {
    UNUSED(w);
    const INode* n = v->chosen;
    if (!n)
        return true;
    if (!strcmp(v->editing, "html"))
        return inspect_ask(v, "DOM.setOuterHTML", "{'nodeId':%d,'outerHTML':%s}", n->id, text) !=
               NULL;
    if (strcmp(v->editing, "attributes") != 0)
        return istyle_done(v, text);
    if (n->type == NODE_TEXT)
        inspect_ask(v, "DOM.setNodeValue", "{'nodeId':%d,'value':%s}", n->id, text);
    else
        inspect_ask(v, "DOM.setAttributesAsText", "{'nodeId':%d,'text':%s,'all':true}", n->id,
                    text);
    v->restyle = true;
    return true;
}

/**
 * InspectPanel.seek: the field finds nodes, but filters the computed values.
 * @param v (Inspect*)
 * @param go (bool)
 * @return (bool)
 */
static bool seek(Inspect* v, bool go) {
    if (v->sub[INSPECT_ELEMENTS] == IVIEW_COMPUTED)
        return false;
    if (go)
        inspect_find(v);
    return true;
}

/**
 * InspectPanel.end.
 * @param v (Inspect*)
 * @return (void)
 */
static void end(Inspect* v) {
    tree_drop(v);
    buf_free(&v->styles);
    buf_free(&v->computed);
    buf_free(&v->facts);
    buf_free(&v->colors);
    istyle_forget_values(v);
    forget_switches(v);
    vec_free(&v->dropped);
    free(v->before);
    free(v->after);
    free(v->sheet);
    free(v->sought);
}

const InspectPanel inspect_elements = {.name  = "Elements",
                                       .find  = "Find",
                                       .tools = tools,
                                       .act   = act,
                                       .place = place,
                                       .shown = shown,
                                       .look  = look,
                                       .rows  = rows,
                                       .paint = paint,
                                       .menu  = imenu_node,
                                       .row   = row,
                                       .edit  = tree_edit,
                                       .done  = done,
                                       .seek  = seek,
                                       .point = point,
                                       .event = on_dom,
                                       .end   = end};
