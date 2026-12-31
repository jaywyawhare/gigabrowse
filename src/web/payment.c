#include "fetch.h"
#include "sw.h"
#include <stdlib.h>

typedef struct Payment {
    WebTarget t;
    Str id, option;
    int type;
    bool shipping, shown;
} Payment;

/**
 * Finalizer of PaymentRequest.
 * @param rt (JSRuntime*)
 * @param p (void*) Payment*
 * @return (void)
 */
static void payment_done(JSRuntime* rt, void* p) {
    free((char*)((Payment*)p)->id.p);
    free((char*)((Payment*)p)->option.p);
}

WEB_CLASS(PaymentRequest, .finalize = payment_done);

#define PAY ((Payment*)w->self)

/**
 * Tell whether a string is a payment method identifier.
 * @param s (Str)
 * @return (bool)
 */
static bool method_ok(Str s) {
    Url u;
    if (url_parse(s, NULL, &u)) {
        bool ok = str_eq(u.scheme, S("https")) && !u.username.n && !u.password.n;
        url_free(&u);
        return ok;
    }
    bool start = true;
    for (size_t i = 0; i < s.n; i++) {
        bool letter = s.p[i] >= 'a' && s.p[i] <= 'z', digit = s.p[i] >= '0' && s.p[i] <= '9';
        if (start ? !letter : !letter && !digit && s.p[i] != '-')
            return false;
        start = s.p[i] == '-';
    }
    return !start;
}

/**
 * Check a payment method that a page names, and that its data can be written down.
 * @param w (WCall*)
 * @param name (Str)
 * @param data (const WVal*)
 * @return (bool) false: threw
 */
static bool method_checked(WCall* w, Str name, const WVal* data) {
    if (!method_ok(name)) {
        web_range_error(w, "'" STR_FMT "' is not a valid payment method identifier.",
                        STR_ARG(name));
        return false;
    }
    return !data->has || data->kind == WT_UNDEF ||
           !js_is_exception(js_json_stringify(w->cx, data->v));
}

/**
 * Check an amount of money.
 * @param w (WCall*)
 * @param item (const WVal*) with a member amount
 * @param amount (int) the place of that member
 * @param total (bool) it may not be negative
 * @return (bool) false: threw
 */
static bool amount_ok(WCall* w, const WVal* item, int amount, bool total) {
    const WVal* a = item->dict[amount].dict;
    Str c         = a[WD_PaymentCurrencyAmount_currency].s;
    Str v         = a[WD_PaymentCurrencyAmount_value].s;
    bool letters  = c.n == 3;
    for (size_t i = 0; letters && i < c.n; i++)
        letters = (c.p[i] | 32) >= 'a' && (c.p[i] | 32) <= 'z';
    if (!letters) {
        web_range_error(w, "'" STR_FMT "' is not a well-formed currency code.", STR_ARG(c));
        return false;
    }
    size_t i = v.n && v.p[0] == '-', digits = 0, points = 0;
    for (; i < v.n; i++) {
        if (v.p[i] >= '0' && v.p[i] <= '9')
            digits++;
        else if (v.p[i] == '.' && digits && !points++)
            digits = 0;
        else
            break;
    }
    if (i < v.n || !digits || (total && v.p[0] == '-')) {
        web_type_error(w, "'" STR_FMT "' is not a valid amount.", STR_ARG(v));
        return false;
    }
    return true;
}

/**
 * Check the amounts of a list of items.
 * @param w (WCall*)
 * @param list (const WVal*) a sequence that may be missing
 * @return (bool) false: threw
 */
static bool items_ok(WCall* w, const WVal* list) {
    for (u32 i = 0; list->has && i < list->seq.n; i++)
        if (!amount_ok(w, &list->seq.v[i], WD_PaymentItem_amount, false))
            return false;
    return true;
}

/**
 * Check the shipping options of a request and find the one that is selected.
 * @param w (WCall*)
 * @param list (const WVal*) a sequence that may be missing
 * @param selected (Str*) stays empty when none is
 * @return (bool) false: threw
 */
static bool options_ok(WCall* w, const WVal* list, Str* selected) {
    for (u32 i = 0; list->has && i < list->seq.n; i++) {
        const WVal* o = list->seq.v[i].dict;
        Str id        = o[WD_PaymentShippingOption_id].s;
        for (u32 k = 0; k < i; k++)
            if (str_eq(id, list->seq.v[k].dict[WD_PaymentShippingOption_id].s)) {
                web_type_error(w, "Two shipping options have the same id.");
                return false;
            }
        if (!amount_ok(w, &list->seq.v[i], WD_PaymentShippingOption_amount, false))
            return false;
        if (o[WD_PaymentShippingOption_selected].b)
            *selected = id;
    }
    return true;
}

/**
 * Check the changes that a request makes for some payment methods.
 * @param w (WCall*)
 * @param list (const WVal*) a sequence that may be missing
 * @return (bool) false: threw
 */
static bool modifiers_ok(WCall* w, const WVal* list) {
    for (u32 i = 0; list->has && i < list->seq.n; i++) {
        const WVal* m     = list->seq.v[i].dict;
        const WVal* total = &m[WD_PaymentDetailsModifier_total];
        if (!method_checked(w, m[WD_PaymentDetailsModifier_supportedMethods].s,
                            &m[WD_PaymentDetailsModifier_data]) ||
            (total->has && !amount_ok(w, total, WD_PaymentItem_amount, true)) ||
            !items_ok(w, &m[WD_PaymentDetailsModifier_additionalDisplayItems]))
            return false;
    }
    return true;
}

WEB_CTOR(PaymentRequest) {
    if (!web_active(w->w) || !w->w->page || !page_feature(w->w->page, S("payment")))
        return web_fail(w, "SecurityError", "This document may not ask for payments.");
    const WSeq* methods = &w->a[0].seq;
    const WVal *d = w->a[1].dict, *o = w->a[2].dict;
    if (!methods->n)
        return web_type_error(w, "At least one payment method is required.");
    for (u32 i = 0; i < methods->n; i++) {
        const WVal* m = methods->v[i].dict;
        if (!method_checked(w, m[WD_PaymentMethodData_supportedMethods].s,
                            &m[WD_PaymentMethodData_data]))
            return JS_EXCEPTION;
    }
    bool shipping = o[WD_PaymentOptions_requestShipping].b;
    Str selected  = {0};
    if (!amount_ok(w, &d[WD_PaymentDetailsInit_total], WD_PaymentItem_amount, true) ||
        !items_ok(w, &d[WD_PaymentDetailsInit_displayItems]) ||
        (shipping && !options_ok(w, &d[WD_PaymentDetailsInit_shippingOptions], &selected)) ||
        !modifiers_ok(w, &d[WD_PaymentDetailsInit_modifiers]))
        return JS_EXCEPTION;
    Payment* p = web_obj_new_ctor(w, sizeof *p);
    if (!p)
        return JS_EXCEPTION;
    char made[40];
    web_client_id(made);
    const WVal* id = &d[WD_PaymentDetailsInit_id];
    p->id          = sw_own(id->has ? id->s : str_c(made));
    p->option      = selected.p ? sw_own(selected) : (Str){0};
    p->shipping    = shipping;
    p->type        = o[WD_PaymentOptions_shippingType].e;
    return p->t.o.self;
}

WEB_GET(PaymentRequest, id) { return web_str(w->w, PAY->id); }

WEB_GET(PaymentRequest, shippingAddress) { return JS_NULL; }

WEB_GET(PaymentRequest, shippingOption) {
    return PAY->option.p ? web_str(w->w, PAY->option) : JS_NULL;
}

WEB_GET(PaymentRequest, shippingType) {
    static const char* const names[] = {[WE_PaymentShippingType_shipping] = "shipping",
                                        [WE_PaymentShippingType_delivery] = "delivery",
                                        [WE_PaymentShippingType_pickup]   = "pickup"};
    return PAY->shipping ? web_str(w->w, str_c(names[PAY->type])) : JS_NULL;
}

WEB_OP(PaymentRequest, show) {
    if (w->a[0].has)
        web_handled(w->w, js_promise_resolve(w->cx, w->a[0].v));
    if (!web_active(w->w))
        return web_fail(w, "AbortError", "The document is not active.");
    if (!web_recent_activation(w->w))
        return web_fail(w, "SecurityError", "show() needs a click or a key press.");
    page_consume_activation(w->w->page);
    if (PAY->shown)
        return web_fail(w, "InvalidStateError", "The request has been shown already.");
    PAY->shown = true;
    return web_fail(w, "NotSupportedError", "There is no handler for these payment methods.");
}

WEB_OP(PaymentRequest, abort) {
    return web_fail(w, "InvalidStateError", "No payment sheet is open.");
}

WEB_OP(PaymentRequest, canMakePayment) {
    if (PAY->shown)
        return web_fail(w, "InvalidStateError", "The request has been shown already.");
    return web_resolved(w->w, JS_FALSE);
}
