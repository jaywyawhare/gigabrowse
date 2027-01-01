#include "ext.h"
#include "os.h"
#include "shelf.h"
#include "window_priv.h"
#include <math.h>
#include <stdio.h>

/**
 * runtime.getPlatformInfo().
 * @param c (ExtCall*)
 * @return (void)
 */
static void platform_info(ExtCall* c) {
    const char* os = ext_system();
    const bool arm = !strcmp(OS_MACHINE, "arm64");
    char text[64];
    snprintf(text, sizeof text, "{\"os\":\"%s\",\"arch\":\"%s\",\"nacl_arch\":\"%s\"}",
             strcmp(os, "windows") ? os : "win", arm ? "arm64" : "x86-64", arm ? "arm" : "x86-64");
    call_done(c, str_c(text));
}

/**
 * runtime.getContexts(filter).
 * @param c (ExtCall*)
 * @return (void)
 */
static void contexts_get(ExtCall* c) {
    static const char* const types[] = {
        "", "TAB", "POPUP", "BACKGROUND", "OFFSCREEN_DOCUMENT", "BACKGROUND"};
    ExtNames want = {0};
    Buf b         = {0};
    names_read(json_get(call_arg(c, 0), "contextTypes"), &want);
    buf_putc(&b, '[');
    for (size_t i = 0; i < peers.n; i++) {
        const ExtPeer* p = peers.p[i];
        bool hit         = !want.n;
        for (size_t k = 0; k < want.n && !hit; k++)
            hit = str_eq(want.p[k], str_c(types[p->role]));
        if (p->e != c->e || p->role == ROLE_SCRIPT || !hit)
            continue;
        Win* w       = NULL;
        Page* page   = peer_page(p);
        const int id = p->role == ROLE_TAB && tab_by_id(p->tab, &w) ? p->tab : -1;
        buf_printf(&b,
                   "%s{\"contextId\":\"%u\",\"contextType\":\"%s\",\"frameId\":%d,\"tabId\":%d,"
                   "\"windowId\":%d,\"incognito\":false",
                   b.n > 1 ? "," : "", p->id, types[p->role], page ? frame_id(page) : -1, id,
                   win_id(w));
        if (page) {
            json_field(&b, "documentUrl", page_url(page)->href);
            json_field(&b, "documentOrigin", page_origin(page));
        }
        buf_putc(&b, '}');
    }
    buf_putc(&b, ']');
    call_done(c, buf_str(&b));
    vec_free(&want);
    buf_free(&b);
}

/**
 * Open the page with the options of an extension, or go to it.
 * @param e (Ext*)
 * @return (void)
 */
void ext_open_options(Ext* e) {
    Buf url = {0};
    if (!e->m->options.n || !app.wins.n)
        return;
    buf_printf(&url, "chrome-extension://%s/" STR_FMT, e->id, STR_ARG(e->m->options));
    for (size_t i = 0; i < app.wins.n; i++)
        for (size_t k = 0; k < app.wins.p[i]->tabs.n; k++)
            if (str_starts(str_c(app.wins.p[i]->tabs.p[k]->url), buf_str(&url))) {
                win_select(app.wins.p[i], (int)k);
                buf_free(&url);
                return;
            }
    win_open(app_front(), buf_str(&url), true, -1);
    buf_free(&url);
}

/**
 * runtime.openOptionsPage().
 * @param c (ExtCall*)
 * @return (void)
 */
static void options_open(ExtCall* c) {
    if (!c->e->m->options.n) {
        call_fail(c, "Could not create an options page.");
        return;
    }
    ext_open_options(c->e);
    call_done(c, S(""));
}

/**
 * runtime.reload().
 * @param c (ExtCall*)
 * @return (void)
 */
static void reload_self(ExtCall* c) {
    const char* why;
    if (!ext_reload(c->e, &why))
        LOGW("ext", "reload: %s", why ? why : "");
    c->e = NULL;
}

/**
 * Functions that have nothing to do here: extensions do not update by themselves, and no page is
 * opened when one is removed.
 * @param c (ExtCall*)
 * @return (void)
 */
static void do_nothing(ExtCall* c) { call_done(c, S("")); }

/**
 * runtime.requestUpdateCheck().
 * @param c (ExtCall*)
 * @return (void)
 */
static void no_update(ExtCall* c) { call_done(c, S("{\"status\":\"no_update\"}")); }

/**
 * extension.isAllowedFileSchemeAccess() and isAllowedIncognitoAccess().
 * @param c (ExtCall*)
 * @return (void)
 */
static void say_no(ExtCall* c) { call_done(c, S("false")); }

/**
 * i18n.getAcceptLanguages().
 * @param c (ExtCall*)
 * @return (void)
 */
static void languages(ExtCall* c) { call_done(c, S("[\"en-US\",\"en\"]")); }

/**
 * i18n.detectLanguage(text): what is not known.
 * @param c (ExtCall*)
 * @return (void)
 */
static void language_of(ExtCall* c) { call_done(c, S("{\"isReliable\":false,\"languages\":[]}")); }

/**
 * management.getSelf().
 * @param c (ExtCall*)
 * @return (void)
 */
static void self_info(ExtCall* c) {
    const Ext* e = c->e;
    Buf b        = {0};
    buf_putc(&b, '{');
    json_field(&b, "id", str_c(e->id));
    json_field(&b, "name", e->m->name);
    json_field(&b, "shortName", e->m->name);
    json_field(&b, "version", e->m->number);
    json_field(&b, "description", e->m->about);
    json_field(&b, "homepageUrl", e->m->home);
    json_field(&b, "installType", e->path ? S("development") : S("sideload"));
    buf_puts(&b, S(",\"type\":\"extension\",\"enabled\":true,\"mayDisable\":true,"
                   "\"offlineEnabled\":true,\"permissions\":[],\"hostPermissions\":[]}"));
    call_done(c, buf_str(&b));
    buf_free(&b);
}

static struct {
    char id[33];
    u32 ctx, n;
    u64 perms;
    ExtLines hosts;
    u32 number;
    int tab;
} asked;

/**
 * Read what a call of chrome.permissions is about.
 * @param o (const Json*) {permissions, origins}
 * @param perms (u64*)
 * @param hosts (ExtPatterns*)
 * @return (bool) false when a name is unknown
 */
static bool perms_read(const Json* o, u64* perms, ExtPatterns* hosts) {
    ExtNames names = {0};
    bool good      = true;
    names_read(json_get(o, "permissions"), &names);
    for (size_t i = 0; i < names.n; i++) {
        const ExtPerm p = perm_named(names.p[i]);
        good &= p != EP__N;
        *perms |= p != EP__N ? EPB_OF(p) : 0;
    }
    names.n = 0;
    names_read(json_get(o, "origins"), &names);
    patterns_read(json_get(o, "origins"), hosts);
    good &= names.n == hosts->n;
    vec_free(&names);
    return good;
}

/**
 * Tell whether each of some hosts is covered by a list.
 * @param l (const ExtPatterns*)
 * @param want (const ExtPatterns*)
 * @return (bool)
 */
static bool hosts_in(const ExtPatterns* l, const ExtPatterns* want) {
    for (size_t i = 0; i < want->n; i++) {
        bool hit = false;
        for (size_t k = 0; k < l->n && !hit; k++)
            hit = pattern_covers(&l->p[k], &want->p[i]);
        if (!hit)
            return false;
    }
    return true;
}

/**
 * permissions.contains(what).
 * @param c (ExtCall*)
 * @return (void)
 */
static void perms_contains(ExtCall* c) {
    u64 perms        = 0;
    ExtPatterns list = {0};
    const bool known = perms_read(call_arg(c, 0), &perms, &list);
    const u64 have   = atomic_load(&c->e->sh->perms);
    call_done(c,
              known && !(perms & ~have) && hosts_in(&c->e->hosts, &list) ? S("true") : S("false"));
    vec_free(&list);
}

/**
 * Append permissions and hosts as chrome.permissions gives them.
 * @param perms (u64)
 * @param hosts (const ExtPatterns*)
 * @param b (Buf*)
 * @return (void)
 */
static void perms_json(u64 perms, const ExtPatterns* hosts, Buf* b) {
    const char* comma = "";
    buf_puts(b, S("{\"permissions\":["));
    for (int i = 0; i < EP__N; i++)
        if (perms & EPB_OF(i)) {
            buf_printf(b, "%s\"%s\"", comma, perm_name(i));
            comma = ",";
        }
    buf_puts(b, S("],\"origins\":["));
    for (size_t i = 0; i < hosts->n; i++) {
        buf_puts(b, i ? S(",") : S(""));
        json_quote(b, hosts->p[i].text);
    }
    buf_puts(b, S("]}"));
}

/**
 * permissions.getAll().
 * @param c (ExtCall*)
 * @return (void)
 */
static void perms_all(ExtCall* c) {
    Buf b = {0};
    perms_json(atomic_load(&c->e->sh->perms), &c->e->hosts, &b);
    call_done(c, buf_str(&b));
    buf_free(&b);
}

/**
 * Tell an extension what it got or lost.
 * @param e (Ext*)
 * @param event (Str)
 * @param perms (u64)
 * @param hosts (const ExtPatterns*)
 * @return (void)
 */
static void perms_tell(Ext* e, Str event, u64 perms, const ExtPatterns* hosts) {
    Buf b = {0};
    buf_putc(&b, '[');
    perms_json(perms, hosts, &b);
    buf_putc(&b, ']');
    ext_fire(e, event, buf_str(&b));
    buf_free(&b);
    ext_rules_ready(e);
    net_start();
    ext_save(e);
}

/**
 * Return the extension that waits for an answer of the user.
 * @param perms (u64*) gets what it asks for
 * @param hosts (ExtPatterns*) gets the hosts, borrowed from a list that lives until the answer
 * @return (Ext*) or NULL
 */
Ext* ext_asking(u64* perms, ExtPatterns* hosts) {
    Ext* e = asked.n ? ext_find(str_c(asked.id)) : NULL;
    ExtPattern p;
    *perms = e ? asked.perms : 0;
    for (size_t i = 0; e && i < asked.hosts.n; i++)
        if (pattern_parse(str_c(asked.hosts.p[i]), &p))
            vec_push(hosts, p);
    return e;
}

/**
 * Return the number of the last question, so that an answer cannot be taken for one to another.
 * @return (u32)
 */
u32 ext_ask_number(void) { return asked.number; }

/**
 * Take it as a no when the page with a question is closed.
 * @param tab (int)
 * @return (void)
 */
void ext_ask_gone(int tab) {
    native_ask_gone(tab);
    if (asked.n && asked.tab == tab)
        ext_answer(false);
}

/**
 * Give an extension the answer of the user.
 * @param yes (bool)
 * @return (void)
 */
void ext_answer(bool yes) {
    u64 perms;
    ExtPatterns hosts = {0};
    Ext* e            = ext_asking(&perms, &hosts);
    if (e && yes) {
        e->granted |= perms;
        for (size_t i = 0; i < asked.hosts.n; i++)
            vec_push(&e->extras, str_dupz(str_c(asked.hosts.p[i])));
        ext_hosts_changed(e);
        perms_tell(e, S("permissions.onAdded"), perms, &hosts);
    }
    if (e)
        reply_done(asked.ctx, asked.n, yes ? S("true") : S("false"));
    vec_free(&hosts);
    for (size_t i = 0; i < asked.hosts.n; i++)
        free(asked.hosts.p[i]);
    vec_free(&asked.hosts);
    asked.n = 0;
}

/**
 * permissions.request(what): asks the user on a page of ours, unless the extension has it.
 * @param c (ExtCall*)
 * @return (void)
 */
static void perms_request(ExtCall* c) {
    u64 perms         = 0;
    ExtPatterns hosts = {0};
    const u64 have    = atomic_load(&c->e->sh->perms);
    if (!perms_read(call_arg(c, 0), &perms, &hosts) ||
        (perms & ~(c->e->m->perms | c->e->m->optional)) ||
        (!hosts_in(&c->e->m->optional_hosts, &hosts) && !hosts_in(&c->e->hosts, &hosts)))
        call_fail(c, "Only permissions specified in the manifest may be requested.");
    else if (!(perms & ~have) && hosts_in(&c->e->hosts, &hosts))
        call_done(c, S("true"));
    else if (!app.wins.n)
        call_done(c, S("false"));
    else {
        ext_answer(false);
        memcpy(asked.id, c->e->id, sizeof asked.id);
        asked.ctx   = c->ctx;
        asked.n     = c->n;
        asked.perms = perms & ~have;
        for (size_t i = 0; i < hosts.n; i++)
            vec_push(&asked.hosts, str_dupz(hosts.p[i].text));
        asked.number++;
        const Tab* t = win_open(app_front(), S("about:extensions?asks=1"), true, -1);
        asked.tab    = t ? t->id : 0;
    }
    vec_free(&hosts);
}

/**
 * permissions.remove(what).
 * @param c (ExtCall*)
 * @return (void)
 */
static void perms_remove(ExtCall* c) {
    u64 perms         = 0;
    ExtPatterns hosts = {0};
    Ext* e            = c->e;
    if (!perms_read(call_arg(c, 0), &perms, &hosts) || perms & e->m->perms) {
        call_fail(c, "You cannot remove required permissions.");
        vec_free(&hosts);
        return;
    }
    perms &= e->granted;
    e->granted &= ~perms;
    bool any = perms != 0;
    for (size_t i = e->extras.n; i-- > 0;)
        for (size_t k = 0; k < hosts.n; k++)
            if (str_eq(str_c(e->extras.p[i]), hosts.p[k].text)) {
                free(e->extras.p[i]);
                vec_remove(&e->extras, i);
                any = true;
                break;
            }
    ext_hosts_changed(e);
    if (any)
        perms_tell(e, S("permissions.onRemoved"), perms, &hosts);
    call_done(c, any ? S("true") : S("false"));
    vec_free(&hosts);
}

/**
 * Append an alarm.
 * @param a (const ExtAlarm*)
 * @param b (Buf*)
 * @return (void)
 */
static void alarm_json(const ExtAlarm* a, Buf* b) {
    buf_printf(b, "{\"scheduledTime\":%.0f", a->at);
    if (a->every > 0)
        buf_printf(b, ",\"periodInMinutes\":%g", a->every / 60000);
    json_field(b, "name", str_c(a->name));
    buf_putc(b, '}');
}

/**
 * Find an alarm.
 * @param e (const Ext*)
 * @param name (Str)
 * @return (size_t) SIZE_MAX when there is none
 */
static size_t alarm_find(const Ext* e, Str name) {
    for (size_t i = 0; i < e->alarms.n; i++)
        if (str_eq(str_c(e->alarms.p[i].name), name))
            return i;
    return SIZE_MAX;
}

/**
 * alarms.create(name?, {when, delayInMinutes, periodInMinutes}).
 * @param c (ExtCall*)
 * @return (void)
 */
static void alarm_create(ExtCall* c) {
    const Json* first = c->args ? c->args->child : NULL;
    const Json* o     = first && first->type != JSON_OBJECT ? first->next : first;
    Str name          = first && first->type == JSON_STRING ? first->text : S("");
    const f64 now     = wall_ms();
    f64 every         = json_num(o, "periodInMinutes", 0) * 60000;
    f64 at            = json_num(o, "when", 0);
    const f64 delay   = json_num(o, "delayInMinutes", every / 60000) * 60000;
    if (!at && !json_get(o, "delayInMinutes") && !(every > 0)) {
        call_fail(c, "At least one of 'when', 'delayInMinutes' or 'periodInMinutes' is needed.");
        return;
    }
    every          = every > 0 ? MAX(every, 30000) : 0;
    at             = at > 0 ? at : now + MAX(delay, 1000);
    const size_t i = alarm_find(c->e, name);
    if (i != SIZE_MAX) {
        c->e->alarms.p[i].at    = at;
        c->e->alarms.p[i].every = every;
    } else if (c->e->alarms.n < 500)
        vec_push(&c->e->alarms, (ExtAlarm){str_dupz(name), at, every});
    call_done(c, S(""));
}

/**
 * alarms.get(name?) and getAll().
 * @param c (ExtCall*)
 * @return (void)
 */
static void alarm_get(ExtCall* c) {
    const Json* first = call_arg(c, 0);
    Buf b             = {0};
    if (str_eq(c->name, S("alarms.get"))) {
        const size_t i = alarm_find(c->e, first ? first->text : S(""));
        if (i != SIZE_MAX)
            alarm_json(&c->e->alarms.p[i], &b);
    } else {
        buf_putc(&b, '[');
        for (size_t i = 0; i < c->e->alarms.n; i++) {
            buf_puts(&b, i ? S(",") : S(""));
            alarm_json(&c->e->alarms.p[i], &b);
        }
        buf_putc(&b, ']');
    }
    call_done(c, buf_str(&b));
    buf_free(&b);
}

/**
 * alarms.clear(name?) and clearAll().
 * @param c (ExtCall*)
 * @return (void)
 */
static void alarm_clear(ExtCall* c) {
    const Json* first = call_arg(c, 0);
    const bool all    = str_eq(c->name, S("alarms.clearAll"));
    const size_t i    = all ? SIZE_MAX : alarm_find(c->e, first ? first->text : S(""));
    const bool any    = all ? c->e->alarms.n > 0 : i != SIZE_MAX;
    for (size_t k = c->e->alarms.n; k-- > 0;)
        if (all || k == i) {
            free(c->e->alarms.p[k].name);
            vec_remove(&c->e->alarms, k);
        }
    call_done(c, any ? S("true") : S("false"));
}

/**
 * Fire the alarms that are due.
 * @param now (f64) wall_ms
 * @return (f64) now_ms() of the next one
 */
f64 alarms_run(f64 now) {
    f64 next = INFINITY;
    for (size_t i = 0; i < exts.n; i++) {
        Ext* e = exts.p[i];
        for (size_t k = e->alarms.n; k-- > 0;) {
            ExtAlarm* a = &e->alarms.p[k];
            if (a->at > now) {
                next = MIN(next, a->at);
                continue;
            }
            Buf b = {0};
            buf_putc(&b, '[');
            alarm_json(a, &b);
            buf_putc(&b, ']');
            if (a->every > 0) {
                a->at = now + a->every;
                next  = MIN(next, a->at);
            } else {
                free(a->name);
                vec_remove(&e->alarms, k);
            }
            ext_fire(e, S("alarms.onAlarm"), buf_str(&b));
            buf_free(&b);
        }
    }
    return next == INFINITY ? next : now_ms() + MAX(next - now, 0) + 1;
}

/**
 * offscreen.createDocument({url}), closeDocument() and hasDocument().
 * @param c (ExtCall*)
 * @return (void)
 */
static void offscreen(ExtCall* c) {
    ExtBack* b = &c->e->offscreen;
    if (str_eq(c->name, S("offscreen.hasDocument"))) {
        call_done(c, b->page ? S("true") : S("false"));
        return;
    }
    if (str_eq(c->name, S("offscreen.closeDocument"))) {
        if (!b->page)
            call_fail(c, "No current offscreen document.");
        else {
            ext_back_close(b);
            call_done(c, S(""));
        }
        return;
    }
    Str url  = json_text(call_arg(c, 0), "url");
    Str base = S("chrome-extension://");
    if (str_starts(url, base) && url.n > base.n + 33 &&
        str_eq(str_sub(url, base.n, base.n + 32), str_c(c->e->id)))
        url = str_sub(url, base.n + 33, url.n);
    if (b->page)
        call_fail(c, "Only a single offscreen document may be created.");
    else if (!url.n || str_find(url, S("://")) >= 0)
        call_fail(c, "Invalid URL.");
    else {
        ext_page_open(c->e, b, rooted(url));
        b->ctx  = c->ctx;
        b->call = c->n;
    }
}

/**
 * privacy.*.get(): what the browser does, and that extensions do not change it.
 * @param c (ExtCall*)
 * @return (void)
 */
static void privacy_get(ExtCall* c) {
    const bool policy = str_find(c->name, S("webRTCIPHandlingPolicy")) >= 0;
    call_done(c, policy ? S("{\"levelOfControl\":\"not_controllable\",\"value\":"
                            "\"disable_non_proxied_udp\"}")
                        : S("{\"levelOfControl\":\"not_controllable\",\"value\":false}"));
}

/**
 * fontSettings.getFontList(): the families that every Mac has, as pages may know them, too.
 * @param c (ExtCall*)
 * @return (void)
 */
static void font_list(ExtCall* c) {
    static const char* const names[] = {"Arial",           "Courier New",  "Georgia",
                                        "Helvetica",       "Menlo",        "Palatino",
                                        "Times New Roman", "Trebuchet MS", "Verdana"};
    Buf b                            = {0};
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        buf_printf(&b, "%s{\"fontId\":\"%s\",\"displayName\":\"%s\"}", i ? "," : "[", names[i],
                   names[i]);
    buf_putc(&b, ']');
    call_done(c, buf_str(&b));
    buf_free(&b);
}

/**
 * idle.queryState(seconds): whether the user is there is not told.
 * @param c (ExtCall*)
 * @return (void)
 */
static void idle_state(ExtCall* c) { call_done(c, S("\"active\"")); }

/**
 * idle.getAutoLockDelay().
 * @param c (ExtCall*)
 * @return (void)
 */
static void idle_delay(ExtCall* c) { call_done(c, S("0")); }

/**
 * sessions.getRecentlyClosed().
 * @param c (ExtCall*)
 * @return (void)
 */
static void sessions_get(ExtCall* c) {
    const ClosedList* all = archive_all();
    Buf b                 = {0};
    int n                 = 0;
    buf_putc(&b, '[');
    for (size_t i = all->n; i-- > 0 && n < 25 && ext_has(c->e, EP_TABS);) {
        if (all->p[i].jar || all->p[i].folder || space_shut(all->p[i].space))
            continue;
        n++;
        buf_printf(&b,
                   "%s{\"lastModified\":0,\"tab\":{\"id\":-1,\"index\":0,\"windowId\":-1,"
                   "\"sessionId\":\"%zu\"",
                   b.n > 1 ? "," : "", i);
        json_field(&b, "url", str_c(all->p[i].url));
        json_field(&b, "title", str_c(all->p[i].title));
        buf_puts(&b, S("}}"));
    }
    buf_putc(&b, ']');
    call_done(c, buf_str(&b));
    buf_free(&b);
}

/**
 * sessions.restore(): opens the tab that was closed last.
 * @param c (ExtCall*)
 * @return (void)
 */
static void sessions_restore(ExtCall* c) {
    if (app.wins.n)
        win_command(app_front(), CMD_REOPEN);
    call_done(c, S("{\"lastModified\":0}"));
}

/**
 * search.query({text, disposition, tabId}).
 * @param c (ExtCall*)
 * @return (void)
 */
static void search_query(ExtCall* c) {
    const Json* o = call_arg(c, 0);
    Str text      = json_text(o, "text");
    Buf q = {0}, url = {0};
    buf_puts(&q, S("? "));
    buf_puts(&q, text);
    if (!app.wins.n || omni_classify(buf_str(&q), app.prof.set.engine, &url) == OMNI_EMPTY)
        call_fail(c, "There is nothing to search for.");
    else {
        const bool here =
            !json_get(o, "disposition") || str_eq(json_text(o, "disposition"), S("CURRENT_TAB"));
        if (here)
            win_navigate(app_front(), buf_str(&url));
        else
            win_open(app_front(), buf_str(&url), true, -1);
        call_done(c, S(""));
    }
    buf_free(&q);
    buf_free(&url);
}

/**
 * downloads.download({url, filename}).
 * @param c (ExtCall*)
 * @return (void)
 */
static void download(ExtCall* c) {
    const Json* o = call_arg(c, 0);
    Str url = json_text(o, "url"), name = json_text(o, "filename");
    for (size_t i = name.n; i-- > 0;)
        if (name.p[i] == '/') {
            name = str_sub(name, i + 1, name.n);
            break;
        }
    if (!is_web_url(url)) {
        call_fail(c, "Invalid URL.");
        return;
    }
    app_download_from(0, url, name, NULL, S(""), S(""));
    call_done(c, S("1"));
}

/**
 * commands.getAll().
 * @param c (ExtCall*)
 * @return (void)
 */
static void commands_all(ExtCall* c) {
    Buf b = {0};
    buf_putc(&b, '[');
    for (size_t i = 0; i < c->e->m->commands.n; i++) {
        const ExtCommand* k = &c->e->m->commands.p[i];
        buf_puts(&b, i ? S(",{") : S("{"));
        json_field(&b, "name", k->name);
        json_field(&b, "description", k->about);
        json_field(&b, "shortcut", ext_command_keys(k));
        buf_putc(&b, '}');
    }
    buf_putc(&b, ']');
    call_done(c, buf_str(&b));
    buf_free(&b);
}

const ExtApiRow api_base[] = {
    {"runtime.getPlatformInfo", 0, false, platform_info},
    {"runtime.getContexts", 0, false, contexts_get},
    {"runtime.openOptionsPage", 0, false, options_open},
    {"runtime.reload", 0, false, reload_self},
    {"runtime.setUninstallURL", 0, false, do_nothing},
    {"runtime.requestUpdateCheck", 0, false, no_update},
    {"extension.isAllowedFileSchemeAccess", 0, false, say_no},
    {"extension.isAllowedIncognitoAccess", 0, false, say_no},
    {"i18n.getAcceptLanguages", 0, true, languages},
    {"i18n.detectLanguage", 0, true, language_of},
    {"management.getSelf", 0, false, self_info},
    {"permissions.contains", 0, false, perms_contains},
    {"permissions.getAll", 0, false, perms_all},
    {"permissions.request", 0, false, perms_request},
    {"permissions.remove", 0, false, perms_remove},
    {"alarms.create", EPB(ALARMS), false, alarm_create},
    {"alarms.get", EPB(ALARMS), false, alarm_get},
    {"alarms.getAll", EPB(ALARMS), false, alarm_get},
    {"alarms.clear", EPB(ALARMS), false, alarm_clear},
    {"alarms.clearAll", EPB(ALARMS), false, alarm_clear},
    {"offscreen.createDocument", EPB(OFFSCREEN), false, offscreen},
    {"offscreen.closeDocument", EPB(OFFSCREEN), false, offscreen},
    {"offscreen.hasDocument", EPB(OFFSCREEN), false, offscreen},
    {"privacy.network.networkPredictionEnabled.get", EPB(PRIVACY), false, privacy_get},
    {"privacy.network.networkPredictionEnabled.set", EPB(PRIVACY), false, do_nothing},
    {"privacy.network.networkPredictionEnabled.clear", EPB(PRIVACY), false, do_nothing},
    {"privacy.network.webRTCIPHandlingPolicy.get", EPB(PRIVACY), false, privacy_get},
    {"privacy.network.webRTCIPHandlingPolicy.set", EPB(PRIVACY), false, do_nothing},
    {"privacy.network.webRTCIPHandlingPolicy.clear", EPB(PRIVACY), false, do_nothing},
    {"privacy.websites.hyperlinkAuditingEnabled.get", EPB(PRIVACY), false, privacy_get},
    {"privacy.websites.hyperlinkAuditingEnabled.set", EPB(PRIVACY), false, do_nothing},
    {"privacy.websites.hyperlinkAuditingEnabled.clear", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.passwordSavingEnabled.get", EPB(PRIVACY), false, privacy_get},
    {"privacy.services.passwordSavingEnabled.set", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.passwordSavingEnabled.clear", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.autofillEnabled.get", EPB(PRIVACY), false, privacy_get},
    {"privacy.services.autofillEnabled.set", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.autofillEnabled.clear", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.autofillAddressEnabled.get", EPB(PRIVACY), false, privacy_get},
    {"privacy.services.autofillAddressEnabled.set", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.autofillAddressEnabled.clear", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.autofillCreditCardEnabled.get", EPB(PRIVACY), false, privacy_get},
    {"privacy.services.autofillCreditCardEnabled.set", EPB(PRIVACY), false, do_nothing},
    {"privacy.services.autofillCreditCardEnabled.clear", EPB(PRIVACY), false, do_nothing},
    {"fontSettings.getFontList", EPB(FONTS), false, font_list},
    {"idle.queryState", EPB(IDLE), false, idle_state},
    {"idle.setDetectionInterval", EPB(IDLE), false, do_nothing},
    {"idle.getAutoLockDelay", EPB(IDLE), false, idle_delay},
    {"sessions.getRecentlyClosed", EPB(SESSIONS), false, sessions_get},
    {"sessions.restore", EPB(SESSIONS), false, sessions_restore},
    {"search.query", EPB(SEARCH), false, search_query},
    {"downloads.download", EPB(DOWNLOADS), false, download},
    {"commands.getAll", 0, false, commands_all},
    {NULL, 0, false, NULL},
};
