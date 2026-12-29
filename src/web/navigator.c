#include "fetch.h"
#include "os.h"

typedef struct Plain {
    WebObj o;
} Plain;

/**
 * Make an object of an interface that has no state.
 * @param w (Web*)
 * @param id (WebIfaceId)
 * @return (JSValue)
 */
static JSValue plain(Web* w, WebIfaceId id) {
    return ((Plain*)web_obj_new(w, id, sizeof(Plain)))->o.self;
}

#define SELF_OF(p) (((WebObj*)(p))->self)

/**
 * Return a promise resolved with v.
 * @param w (WCall*)
 * @param v (JSValue)
 * @return (JSValue)
 */
static JSValue resolved(WCall* w, JSValue v) {
    JSValue p = js_promise_new(w->w->cx);
    js_resolve(w->w->cx, p, v);
    return p;
}

/**
 * Return the user agent string of the browser, borrowed; a default without a network.
 * @param w (Web*)
 * @return (Str)
 */
static Str user_agent(Web* w) {
    if (w->ua.n)
        return w->ua;
    if (page_acts(w->page)->agent.n)
        return page_acts(w->page)->agent;
    Browser* b = w->page ? page_browser(w->page) : NULL;
    Str s      = b && browser_net(b) ? net_user_agent(browser_net(b)) : S("");
    return s.n ? s : str_c(net_default_user_agent());
}

/**
 * Return the string that navigator.userAgent has and requests send, borrowed.
 * @param w (Web*)
 * @return (Str)
 */
Str web_user_agent(Web* w) { return user_agent(w); }

/**
 * Tell whether requests ask for data not to be sold.
 * @param w (Web*)
 * @return (bool)
 */
bool web_gpc(Web* w) {
    Browser* b = w->page ? page_browser(w->page) : NULL;
    return b && browser_net(b) ? net_gpc(browser_net(b)) : w->gpc;
}

WEB_CLASS(Navigator, .trace = NULL);

/**
 * Return the Navigator of a window, the same object each time.
 * @param w (Web*)
 * @return (JSValue)
 */
static JSValue navigator(Web* w) {
    static const char k;
    JSValue v = *web_same(w, w, WI_Window, &k);
    if (!v) {
        v                              = plain(w, WI_Navigator);
        *web_same(w, w, WI_Window, &k) = v;
    }
    return v;
}

WEB_GET(Window, navigator) { return navigator(w->self); }

WEB_CLASS(WorkerNavigator, .trace = NULL);

WEB_GET(WorkerGlobalScope, navigator) {
    static const char k;
    Web* me   = w->w;
    JSValue v = *web_same(me, me, WI_WorkerGlobalScope, &k);
    if (!v) {
        v                                           = plain(me, WI_WorkerNavigator);
        *web_same(me, me, WI_WorkerGlobalScope, &k) = v;
    }
    return v;
}

WEB_GET(Window, clientInformation) { return navigator(w->self); }

WEB_GET(NavigatorID, appCodeName) { return web_str(w->w, S("Mozilla")); }

WEB_GET(NavigatorID, appName) { return web_str(w->w, S("Netscape")); }

WEB_GET(NavigatorID, appVersion) {
    Str u = user_agent(w->w);
    return web_str(w->w, str_starts(u, S("Mozilla/")) ? str_sub(u, 8, u.n) : u);
}

WEB_GET(NavigatorID, platform) {
    const Str acted = page_acts(w->w->page)->platform;
    return web_str(w->w, acted.n ? acted : str_c(os_brand.platform));
}

WEB_GET(NavigatorID, product) { return web_str(w->w, S("Gecko")); }

WEB_GET(NavigatorID, productSub) { return web_str(w->w, S("20030107")); }

WEB_GET(NavigatorID, userAgent) { return web_str(w->w, user_agent(w->w)); }

WEB_GET(NavigatorID, vendor) { return web_str(w->w, S("Google Inc.")); }

WEB_GET(NavigatorID, vendorSub) { return web_str(w->w, S("")); }

/**
 * Cut the first language off a list as Accept-Language has it, without its weight.
 * @param list (Str*)
 * @return (Str)
 */
static Str next_language(Str* list) {
    const ptrdiff_t end = str_find_ch(*list, ',');
    Str one             = str_sub(*list, 0, end < 0 ? list->n : (size_t)end);
    *list               = end < 0 ? S("") : str_sub(*list, (size_t)end + 1, list->n);
    const ptrdiff_t q   = str_find_ch(one, ';');
    return str_trim(q < 0 ? one : str_sub(one, 0, (size_t)q));
}

WEB_GET(NavigatorLanguage, language) {
    Str acted = page_acts(w->w->page)->languages;
    return web_str(w->w, acted.n ? next_language(&acted) : S("en-US"));
}

WEB_GET(NavigatorLanguage, languages) {
    static const char k;
    WebIfaceId id = web_iface_of(w->this_val);
    JSValue v     = *web_same(w->w, w->self, id, &k);
    if (v)
        return v;
    Str acted = page_acts(w->w->page)->languages, usual = S("en-US,en");
    Str* list = acted.n ? &acted : &usual;
    JSValue l = js_array(w->cx, NULL, 0);
    while (list->n)
        js_array_push(w->cx, l, web_str(w->w, next_language(list)));
    v                                       = web_frozen(w->w, l);
    return *web_same(w->w, w->self, id, &k) = v;
}

WEB_GET(NavigatorOnLine, onLine) { return js_bool(!page_acts(w->w->page)->offline); }

WEB_GET(GlobalPrivacyControl, globalPrivacyControl) { return js_bool(web_gpc(w->w)); }

WEB_GET(NavigatorCookies, cookieEnabled) {
    return js_bool(!w->w->page || !page_sandboxed_origin(w->w->page));
}

WEB_GET(NavigatorConcurrentHardware, hardwareConcurrency) {
    static const u8 macs[] = {8, 10, 11, 12, 14, 15, 16}, others[] = {4, 6, 8, 12, 16};
    const u64 mask = w->w->mask, pick = mask >> 16 & 0xFFFF;
    return js_int(!mask                ? os_cpus()
                  : os_brand.meta_keys ? macs[pick % ARRAY_LEN(macs)]
                                       : others[pick % ARRAY_LEN(others)]);
}

WEB_GET(Navigator, maxTouchPoints) { return js_int(page_acts(w->w->page)->touch); }

static bool g_driven;

/**
 * Say that a program holds the wheel, which pages are told (WebDriver, navigator.webdriver).
 * @param on (bool)
 * @return (void)
 */
void web_set_driven(bool on) { g_driven = on; }

/**
 * Tell whether a program drives this browser, as far as web_set_driven was told.
 * @return (bool)
 */
bool web_driven(void) { return g_driven; }

WEB_GET(NavigatorAutomationInformation, webdriver) { return js_bool(g_driven); }

WEB_GET(NavigatorDeviceMemory, deviceMemory) { return js_int(8); }

/**
 * Make the client hints array of brands and versions, as in the user agent string; full: 4 parts.
 * @param w (Web*)
 * @param full (bool)
 * @return (JSValue)
 */
static JSValue brands(Web* w, bool full) {
    const Str now       = full ? S(NET_UA_VERSION ".0.0.0") : S(NET_UA_VERSION);
    const Str row[3][2] = {{S("Google Chrome"), now},
                           {S("Not/A)Brand"), full ? S("8.0.0.0") : S("8")},
                           {S("Chromium"), now}};
    JSValue a           = js_array(w->cx, NULL, 0);
    for (int k = 0; k < 3; k++) {
        JSValue o = js_object(w->cx);
        js_set(w->cx, o, S("brand"), web_str(w, row[k][0]));
        js_set(w->cx, o, S("version"), web_str(w, row[k][1]));
        js_array_push(w->cx, a, o);
    }
    return a;
}

WEB_CLASS(NavigatorUAData, .trace = NULL);

WEB_GET(NavigatorUA, userAgentData) {
    static const char k;
    WebIfaceId id = web_iface_of(w->this_val);
    JSValue v     = *web_same(w->w, w->self, id, &k);
    if (!v) {
        v                                = plain(w->w, WI_NavigatorUAData);
        *web_same(w->w, w->self, id, &k) = v;
    }
    return v;
}

WEB_GET(NavigatorUAData, brands) {
    static const char k;
    JSValue v = *web_same(w->w, w->self, WI_NavigatorUAData, &k);
    if (!v) {
        v                                                = web_frozen(w->w, brands(w->w, false));
        *web_same(w->w, w->self, WI_NavigatorUAData, &k) = v;
    }
    return v;
}

WEB_GET(NavigatorUAData, mobile) { return js_bool(os_brand.mobile); }

WEB_GET(NavigatorUAData, platform) { return web_str(w->w, str_c(os_brand.hint)); }

/**
 * Make the object with brands, mobile and platform for NavigatorUAData.
 * @param w (Web*)
 * @return (JSValue)
 */
static JSValue ua_json(Web* w) {
    JSValue o = js_object(w->cx);
    js_set(w->cx, o, S("brands"), brands(w, false));
    js_set(w->cx, o, S("mobile"), js_bool(os_brand.mobile));
    js_set(w->cx, o, S("platform"), web_str(w, str_c(os_brand.hint)));
    return o;
}

WEB_OP(NavigatorUAData, toJSON) { return ua_json(w->w); }

/**
 * Task: resolve the promise pair[0] with pair[1].
 * @param w (Web*)
 * @param pair (JSValue)
 * @param ud (void*)
 * @return (void)
 */
static void resolve_with(Web* w, JSValue pair, void* ud) {
    js_resolve(w->cx, js_get_index(w->cx, pair, 0), js_get_index(w->cx, pair, 1));
}

WEB_OP(NavigatorUAData, getHighEntropyValues) {
    JSValue o = ua_json(w->w);
    for (u32 i = 0; i < w->a[0].seq.n; i++) {
        Str h     = w->a[0].seq.v[i].s;
        JSValue v = str_eq(h, S("architecture"))      ? web_str(w->w, S("arm"))
                    : str_eq(h, S("bitness"))         ? web_str(w->w, S("64"))
                    : str_eq(h, S("model"))           ? web_str(w->w, S(""))
                    : str_eq(h, S("platformVersion")) ? web_str(w->w, S("15.0.0"))
                    : str_eq(h, S("uaFullVersion"))
                        ? js_get(w->cx, js_get_index(w->cx, brands(w->w, true), 0), S("version"))
                    : str_eq(h, S("fullVersionList")) ? brands(w->w, true)
                    : str_eq(h, S("wow64"))           ? JS_FALSE
                                                      : 0;
        if (str_eq(h, S("formFactors"))) {
            JSValue d = web_str(w->w, S("Desktop"));
            v         = js_array(w->cx, &d, 1);
        }
        if (v)
            js_set(w->cx, o, h, v);
    }
    JSValue pair[2] = {js_promise_new(w->w->cx), o};
    web_post_task(w->w, resolve_with, js_array(w->w->cx, pair, 2), NULL, 0);
    return pair[0];
}

WEB_CLASS(NetworkInformation, .trace = NULL);

WEB_GET(NavigatorNetworkInformation, connection) {
    return SELF_OF(web_obj_new(w->w, WI_NetworkInformation, sizeof(WebTarget)));
}

WEB_GET(NetworkInformation, effectiveType) { return web_str(w->w, S("4g")); }

WEB_GET(NetworkInformation, downlink) { return js_number(10); }

WEB_GET(NetworkInformation, rtt) { return js_int(50); }

WEB_GET(NetworkInformationSaveData, saveData) { return JS_FALSE; }

WEB_CLASS(BatteryManager, .trace = NULL);

WEB_OP(Navigator, getBattery) {
    static const char k;
    JSValue v = *web_same(w->w, w->self, WI_Navigator, &k);
    if (!v) {
        v = resolved(w, SELF_OF(web_obj_new(w->w, WI_BatteryManager, sizeof(WebTarget))));
        *web_same(w->w, w->self, WI_Navigator, &k) = v;
    }
    return v;
}

WEB_GET(BatteryManager, charging) { return JS_TRUE; }

WEB_GET(BatteryManager, chargingTime) { return js_int(0); }

WEB_GET(BatteryManager, dischargingTime) { return js_number(INFINITY); }

WEB_GET(BatteryManager, level) { return js_int(1); }

WEB_OP(Navigator, vibrate) { return JS_FALSE; }

WEB_CLASS(UserActivation, .trace = NULL);

WEB_GET(Navigator, userActivation) { return plain(w->w, WI_UserActivation); }

/**
 * Tell whether the window has "transient activation": input in the last 5 seconds.
 * @param w (Web*)
 * @return (bool)
 */
bool web_recent_activation(Web* w) {
    f64 t = w->page ? page_last_activation(w->page) : 0;
    return t && now_ms() - t < 5000;
}

WEB_GET(UserActivation, hasBeenActive) {
    Web* o = ((WebObj*)w->self)->w;
    return js_bool(o->page && page_last_activation(o->page));
}

WEB_GET(UserActivation, isActive) { return js_bool(web_recent_activation(((WebObj*)w->self)->w)); }

WEB_CLASS(StorageManager, .trace = NULL);

WEB_GET(NavigatorStorage, storage) { return plain(w->w, WI_StorageManager); }

/**
 * Count what an origin has stored.
 * @param w (Web*)
 * @param usage (f64*) bytes
 * @return (bool) false: nothing is stored for it, nor may it be asked for
 */
static bool stored(Web* w, f64* usage) {
    Buf key = {0};
    web_storage_key(w, &key);
    const bool ok = !str_eq(buf_str(&key), S("null"));
    if (ok)
        *usage = web_storage_usage(w) +
                 (f64)(web_caches_usage(w) + web_idb_usage(web_profile_dir(w), buf_str(&key)));
    buf_free(&key);
    return ok;
}

f64 web_quota = 1073741824.0;

/**
 * Change how much an origin may keep; for tests.
 * @param bytes (f64)
 * @return (void)
 */
void web_use_quota(f64 bytes) { web_quota = bytes; }

WEB_OP(StorageManager, estimate) {
    f64 usage;
    if (!stored(w->w, &usage))
        return web_type_error(w, "The document has an origin of its own and no storage.");
    JSValue o = js_object(w->cx);
    js_set(w->cx, o, S("quota"), js_number(WEB_QUOTA));
    js_set(w->cx, o, S("usage"), js_number(usage));
    return resolved(w, o);
}

WEB_CLASS(DeprecatedStorageQuota, .trace = NULL);

WEB_GET(Navigator, webkitTemporaryStorage) { return plain(w->w, WI_DeprecatedStorageQuota); }

/**
 * Task: call the function that comes first in a list with the rest of it.
 * @param w (Web*)
 * @param list (JSValue)
 * @param ud (void*) unused
 * @return (void)
 */
static void call_back(Web* w, JSValue list, void* ud) {
    UNUSED(ud);
    const JSValue fn     = js_get_index(w->cx, list, 0);
    const JSValue args[] = {js_get_index(w->cx, list, 1), js_get_index(w->cx, list, 2)};
    if (js_is_function(fn))
        web_call_report(w, fn, JS_UNDEFINED, (int)js_length(w->cx, list) - 1, args);
    HOLD(list);
}

/**
 * Answer a question about storage in a task: with numbers, or an error where there is none.
 * @param w (WCall*)
 * @param good (JSValue) function, or undefined
 * @param bad (JSValue) likewise
 * @param first (f64) less than 0: the bytes in use, and the quota after them
 * @return (JSValue)
 */
static JSValue quota_answer(WCall* w, JSValue good, JSValue bad, f64 first) {
    f64 usage            = 0;
    const bool ok        = stored(w->w, &usage);
    const JSValue give[] = {
        ok ? good : bad,
        ok ? js_number(first < 0 ? usage : first)
           : web_dom_exception(w->w, S("NotSupportedError"), S("The document has no storage.")),
        js_number(WEB_QUOTA)};
    web_post_task(w->w, call_back, js_array(w->cx, give, ok && first < 0 ? 3 : 2), NULL, 0);
    return JS_UNDEFINED;
}

WEB_OP(DeprecatedStorageQuota, queryUsageAndQuota) {
    return quota_answer(w, w->a[0].v, w->a[1].v, -1);
}

WEB_OP(DeprecatedStorageQuota, requestQuota) {
    return quota_answer(w, w->a[1].v, w->a[2].v, (f64)MIN(w->a[0].ul, (u64)WEB_QUOTA));
}

/**
 * Tell whether a site may handle this scheme: on the safelist, or web+ and letters.
 * @param s (Str)
 * @return (bool)
 */
static bool scheme_allowed(Str s) {
    static const char* const ok[] = {
        "bitcoin", "cabal", "dat",  "did",         "dweb", "ethereum", "ftp",    "ftps",   "geo",
        "hyper",   "im",    "ipfs", "ipns",        "irc",  "ircs",     "magnet", "mailto", "matrix",
        "mms",     "news",  "nntp", "openpgp4fpr", "sftp", "sip",      "sms",    "smsto",  "ssb",
        "ssh",     "tel",   "urn",  "webcal",      "wtai", "xmpp"};
    for (size_t i = 0; i < ARRAY_LEN(ok); i++)
        if (str_ieq(s, str_c(ok[i])))
            return true;
    if (s.n < 5 || !str_ieq(str_sub(s, 0, 4), S("web+")))
        return false;
    for (size_t i = 4; i < s.n; i++)
        if ((s.p[i] | 32) < 'a' || (s.p[i] | 32) > 'z')
            return false;
    return true;
}

/**
 * Check the scheme and URL arguments of (un)registerProtocolHandler(); false when it threw.
 * @param w (WCall*)
 * @return (bool)
 */
static bool handler_ok(WCall* w) {
    Str scheme = w->a[0].s, url = w->a[1].s;
    Document* d = w->w->doc;
    if (!scheme_allowed(scheme)) {
        web_fail(w, "SecurityError",
                 "The scheme '" STR_FMT "' doesn't belong to the scheme allowlist. Please prefix "
                 "non-allowlisted schemes with the string 'web+'.",
                 STR_ARG(scheme));
        return false;
    }
    if (str_find(url, S("%s")) < 0) {
        web_fail(w, "SyntaxError", "The url provided ('" STR_FMT "') does not contain '%%s'.",
                 STR_ARG(url));
        return false;
    }
    Buf b = {0}, me = {0};
    Url u;
    bool ok = d && web_resolve_url(d, url, &b) && url_parse(buf_str(&b), NULL, &u);
    if (!ok) {
        buf_free(&b);
        web_fail(w, "SyntaxError",
                 "The custom handler URL created by removing '%%s' and prepending '" STR_FMT
                 "' is invalid.",
                 STR_ARG(d ? d->base_url : S("")));
        return false;
    }
    buf_free(&b);
    url_origin(&u, &b);
    web_origin(w->w, &me);
    ok = (str_eq(u.scheme, S("http")) || str_eq(u.scheme, S("https"))) &&
         str_eq(buf_str(&b), buf_str(&me));
    url_free(&u);
    buf_free(&b);
    buf_free(&me);
    if (!ok)
        web_fail(w, "SecurityError", "Can only register custom handler in the document's origin.");
    return ok;
}

WEB_OP(Navigator, registerProtocolHandler) {
    if (!handler_ok(w))
        return JS_EXCEPTION;
    web_console_error(w->w,
                      S("This browser hands links of other schemes to the system; the page was not "
                        "registered as a handler."),
                      S(""), 0);
    return JS_UNDEFINED;
}

WEB_OP(Navigator, unregisterProtocolHandler) { return handler_ok(w) ? JS_UNDEFINED : JS_EXCEPTION; }
