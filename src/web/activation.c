#include "forms.h"

typedef enum {
    IT_NONE,
    IT_CHECKBOX,
    IT_RADIO,
    IT_SUBMIT,
    IT_IMAGE,
    IT_RESET,
    IT_FILE,
    IT_COLOR,
    IT_BUTTON
} InputType;

/**
 * Classify a button or input element by its type attribute; IT_NONE for all others.
 * @param e (const Element*)
 * @return (InputType)
 */
static InputType input_type(const Element* e) {
    if (e->tag == T_button) {
        Str t = el_get(e, A_type);
        return str_ieq(t, S("reset")) ? IT_RESET : str_ieq(t, S("button")) ? IT_BUTTON : IT_SUBMIT;
    }
    if (e->tag != T_input)
        return IT_NONE;
    static const char* const n[] = {"",      "checkbox", "radio", "submit", "image",
                                    "reset", "file",     "color", "button"};
    Str t                        = el_get(e, A_type);
    for (int i = 1; i < (int)ARRAY_LEN(n); i++)
        if (str_ieq(t, str_c(n[i])))
            return (InputType)i;
    return IT_NONE;
}

/**
 * Tell whether e is the first summary child of a details element.
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_summary(const Element* e) {
    if (!el_is(&e->n, T_summary) || !e->n.parent || !el_is(e->n.parent, T_details))
        return false;
    for (Node* n = e->n.parent->first; n; n = n->next)
        if (el_is(n, T_summary))
            return n == &e->n;
    return false;
}

/**
 * Return e when it has activation behavior for a click, else NULL.
 * @param e (Element*)
 * @return (Element*)
 */
Element* web_activation_target(Element* e) {
    if (el_is_svg(&e->n, T_a))
        return el_has(e, A_href) || el_has(e, A_xlink_href) ? e : NULL;
    if (e->ns != NS_HTML)
        return NULL;
    switch (e->tag) {
    case T_a:
    case T_area:
        return el_has(e, A_href) ? e : NULL;
    case T_label:
        return web_label_control(e) ? e : NULL;
    case T_summary:
        return is_summary(e) ? e : NULL;
    case T_input:
        if (web_el_disabled(e) || str_ieq(el_get(e, A_type), S("hidden")))
            return NULL;
        if (input_type(e) == IT_NONE)
            for (Node* n = e->n.parent; n; n = flat_parent(n))
                if (el_is(n, T_a) && el_has((Element*)n, A_href))
                    return NULL;
        return e;
    case T_button:
        return e;
    }
    return NULL;
}

/**
 * Tell whether n is HTML "interactive content" or an SVG link.
 * @param n (const Node*)
 * @return (bool)
 */
static bool interactive(const Node* n) {
    if (!is_el(n))
        return false;
    const Element* e = (const Element*)n;
    if (el_is_svg(n, T_a))
        return el_has(e, A_href) || el_has(e, A_xlink_href);
    if (e->ns != NS_HTML)
        return false;
    switch (e->tag) {
    case T_a:
        return el_has(e, A_href);
    case T_audio:
    case T_video:
        return el_has(e, A_controls);
    case T_img:
        return el_has(e, ATOM("usemap"));
    case T_input:
        return !str_ieq(el_get(e, A_type), S("hidden"));
    case T_button:
    case T_details:
    case T_embed:
    case T_iframe:
    case T_label:
    case T_select:
    case T_textarea:
        return true;
    }
    return false;
}

/**
 * Tell whether the click landed on interactive content inside of self.
 * @param ev (WebEvent*)
 * @param self (const Node*)
 * @return (bool)
 */
static bool hit_other(WebEvent* ev, const Node* self) {
    for (Node* n = web_unwrap_node(ev->load_target ? ev->load_target : ev->target); n && n != self;
         n       = flat_parent(n))
        if (interactive(n))
            return true;
    return false;
}

typedef struct Pre {
    bool checked, indeterminate;
    Element* other;
    JSValue* other_js;
    JSRuntime* rt;
} Pre;

/**
 * Toggle a checkbox or radio before dispatch; the state goes to web_activation, NULL if none.
 * @param w (Web*)
 * @param e (Element*)
 * @param ev (WebEvent*)
 * @return (void*)
 */
void* web_pre_activation(Web* w, Element* e, WebEvent* ev) {
    InputType t = el_is(&e->n, T_input) ? input_type(e) : IT_NONE;
    if (t != IT_CHECKBOX && t != IT_RADIO)
        return NULL;
    Pre* p           = xcalloc(1, sizeof *p);
    p->rt            = w->rt->rt;
    p->checked       = control_checked(e);
    p->indeterminate = e->state & EL_INDETERMINATE;
    if (t == IT_CHECKBOX) {
        control_set_checked(e, !p->checked, true);
        el_set_state(e, EL_INDETERMINATE, false);
        return p;
    }
    p->other = control_radio_checked(e);
    if (p->other == e)
        p->other = NULL;
    if (p->other)
        p->other_js = js_root(p->rt, web_wrap_node(w, &p->other->n));
    control_set_checked(e, true, true);
    return p;
}

/**
 * Let the page act on a link or picker element that is in the document.
 * @param w (Web*)
 * @param e (Element*)
 * @param ev (WebEvent*)
 * @return (void)
 */
static void follow(Web* w, Element* e, WebEvent* ev) {
    const bool loose = el_is(&e->n, T_a) || (el_is(&e->n, T_input) && input_type(e) == IT_FILE);
    if (w->page && (e->n.in_document || loose))
        page_activate(w->page, e, ev->mouse);
}

/**
 * Finish a click on a checkbox or radio button: undo its change or fire input and change; frees p.
 * @param w (Web*)
 * @param e (Element*)
 * @param p (Pre*)
 * @param canceled (bool)
 * @return (void)
 */
static void finish_toggle(Web* w, Element* e, Pre* p, bool canceled) {
    bool same = p->checked == control_checked(e) && !p->indeterminate;
    if (canceled) {
        control_set_checked(e, p->checked, true);
        el_set_state(e, EL_INDETERMINATE, p->indeterminate);
        Element* o = p->other_js ? (Element*)web_unwrap_node(*p->other_js) : NULL;
        if (o && !control_radio_checked(o))
            control_set_checked(o, true, true);
    } else if (e->n.in_document && !(same && input_type(e) == IT_RADIO)) {
        Web* me      = web_of_node(&e->n);
        JSValue self = web_wrap_node(w, &e->n);
        web_fire(me, self, S("input"), (EventInit){.bubbles = true, .composed = true});
        web_fire(me, self, S("change"), (EventInit){.bubbles = true});
    }
    if (p->other_js)
        js_unroot(p->rt, p->other_js);
    free(p);
}

/**
 * Open or close the <details> of a summary, unless the click was on something interactive in it.
 * @param e (Element*)
 * @param ev (WebEvent*)
 * @return (void)
 */
static void toggle_details(Element* e, WebEvent* ev) {
    if (hit_other(ev, &e->n))
        return;
    Element* d = (Element*)e->n.parent;
    if (el_has(d, A_open))
        el_remove_attr(d, A_open);
    else
        el_set(d, A_open, S(""));
}

/**
 * Click the control of a label, unless the click was on it or on something interactive.
 * @param me (Web*)
 * @param e (Element*)
 * @param ev (WebEvent*)
 * @return (void)
 */
static void click_labeled(Web* me, Element* e, WebEvent* ev) {
    Element* c = web_label_control(e);
    Node* hit  = web_unwrap_node(ev->load_target ? ev->load_target : ev->target);
    if (!c || !hit || web_el_disabled(c) || node_contains(&c->n, hit))
        return;
    for (Node* n = hit; n && n != &e->n; n = n->parent)
        if (is_el(n) && (web_activation_target((Element*)n) || interactive(n)))
            return;
    web_click(me, c, ev->trusted);
}

/**
 * Tell whether e is a button of type "auto" with a command, which is not for submitting.
 * @param e (const Element*)
 * @return (bool)
 */
static bool is_command_button(const Element* e) {
    Str type = el_get(e, A_type);
    return e->tag == T_button && !str_ieq(type, S("submit")) && !str_ieq(type, S("reset")) &&
           !str_ieq(type, S("button")) &&
           (el_has(e, atom(S("command"))) || el_has(e, atom(S("commandfor"))));
}

/**
 * Activation behavior of a button: submit or reset its form, or invoke its target.
 * @param me (Web*)
 * @param e (Element*)
 * @param ev (WebEvent*)
 * @return (void)
 */
static void press_button(Web* me, Element* e, WebEvent* ev) {
    const Node* hit = web_unwrap_node(ev->load_target ? ev->load_target : ev->target);
    InputType t     = input_type(e);
    Element* form   = web_form_owner(e);
    bool command = is_command_button(e), submits = t == IT_SUBMIT || t == IT_IMAGE;
    if (form && command) {
        if (el_has(e, atom(S("commandfor"))))
            web_invoke_button(me, e, hit);
    } else if (form && form->n.in_document && t == IT_RESET) {
        if (me->rt->form_reset)
            me->rt->form_reset(me, form);
    } else if (form && form->n.in_document && submits) {
        if (t == IT_IMAGE)
            web_image_button_hit(me, e, ev->mouse);
        if (me->rt->form_submit) {
            me->rt->user_submits = ev->trusted;
            me->rt->form_submit(me, form, e);
            me->rt->user_submits = false;
        }
    } else if (submits || t == IT_RESET || t == IT_BUTTON)
        web_invoke_button(me, e, hit);
}

/**
 * Run the activation behavior after dispatch, or undo pre (which it frees) when canceled.
 * @param w (Web*)
 * @param e (Element*)
 * @param ev (WebEvent*)
 * @param pre (void*)
 * @param canceled (bool)
 * @return (void)
 */
void web_activation(Web* w, Element* e, WebEvent* ev, void* pre, bool canceled) {
    Web* me      = web_of_node(&e->n);
    JSValue self = web_wrap_node(w, &e->n);
    if (pre)
        finish_toggle(w, e, pre, canceled);
    else if (canceled || !me || me->dead)
        ;
    else if (el_is_svg(&e->n, T_a) || e->tag == T_a || e->tag == T_area)
        follow(me, e, ev);
    else if (is_summary(e))
        toggle_details(e, ev);
    else if (e->tag == T_label)
        click_labeled(me, e, ev);
    else if (web_el_disabled(e))
        ;
    else if (input_type(e) == IT_FILE || input_type(e) == IT_COLOR)
        follow(me, e, ev);
    else
        press_button(me, e, ev);
    UNUSED(self);
}

/**
 * "fire a synthetic pointer event" named click
 * @param w (Web*)
 * @param e (Element*)
 * @param trusted (bool)
 * @return (void)
 */
void web_click(Web* w, Element* e, bool trusted) {
    NodeX* x = nodex(&e->n);
    if (x->in_click)
        return;
    x->in_click  = true;
    JSValue self = web_wrap_node(w, &e->n);
    WebEvent* ev = web_event_new(w, WI_PointerEvent, S("click"), (EventInit){true, true, true});
    ev->trusted  = trusted;
    web_event_set(ev, "view", web_window(w));
    web_event_set(ev, "pointerId", js_int(-1));
    web_dispatch(w, self, ev);
    Node* n = web_unwrap_node(self);
    if (n)
        nodex(n)->in_click = false;
}

WEB_OP(HTMLElement, click) {
    if (el_is(NODE, T_input) || el_is(NODE, T_button) || el_is(NODE, T_select) ||
        el_is(NODE, T_textarea) || web_ce_is_face(ELEM))
        if (web_el_disabled(ELEM))
            return JS_UNDEFINED;
    Web* me = web_of_node(NODE);
    if (me)
        web_click(me, ELEM, false);
    return JS_UNDEFINED;
}
