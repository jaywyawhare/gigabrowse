#include "ext.h"
#include "os.h"
#include <stdio.h>

enum { MANIFEST_MAX = 1 << 20, MESSAGES_MAX = 8 << 20, LIST_MAX = 2000 };

static const char* const perm_names[] = {
#define X(id, name) name,
    EXT_PERMISSIONS(X)
#undef X
};

/**
 * Return the permission with a name.
 * @param name (Str)
 * @return (ExtPerm) EP__N when we do not know it
 */
ExtPerm perm_named(Str name) {
    int i = 0;
    while (i < EP__N && !str_eq(str_c(perm_names[i]), name))
        i++;
    return (ExtPerm)i;
}

/**
 * Return the name of a permission.
 * @param p (ExtPerm)
 * @return (const char*)
 */
const char* perm_name(ExtPerm p) { return perm_names[p]; }

/**
 * Return a path without the slash that it may begin with, or ./
 * @param path (Str)
 * @return (Str)
 */
Str rooted(Str path) {
    while (str_starts(path, S("./")))
        path = str_sub(path, 2, path.n);
    while (path.n && path.p[0] == '/')
        path = str_sub(path, 1, path.n);
    return path;
}

/**
 * Overwrite the comments of a JSON text with spaces; manifests may have them.
 * @param b (Buf*)
 * @return (void)
 */
static void blank_comments(Buf* b) {
    enum { CODE, TEXT, LINE, BLOCK } in = CODE;

    for (size_t i = 0; i < b->n; i++) {
        const char c = b->p[i], next = i + 1 < b->n ? b->p[i + 1] : 0;
        if (in == TEXT) {
            i += c == '\\';
            in = c == '"' ? CODE : TEXT;
        } else if (in == CODE && c == '/' && (next == '/' || next == '*')) {
            in        = next == '/' ? LINE : BLOCK;
            b->p[i++] = ' ';
            b->p[i]   = ' ';
        } else if (in == CODE)
            in = c == '"' ? TEXT : CODE;
        else if (in == LINE && c == '\n')
            in = CODE;
        else {
            b->p[i] = ' ';
            if (in == BLOCK && c == '*' && next == '/') {
                b->p[++i] = ' ';
                in        = CODE;
            }
        }
    }
}

/**
 * Return a text in small letters.
 * @param s (Str)
 * @param out (char[128])
 * @return (Str) empty when it is too long
 */
static Str lower(Str s, char out[128]) {
    if (s.n >= 128)
        return S("");
    for (size_t i = 0; i < s.n; i++)
        out[i] = (char)ch_lower(s.p[i]);
    return str_n(out, s.n);
}

/**
 * Append a message with the content of its named places; those with numbers stay.
 * @param m (const Json*) with message and placeholders
 * @param out (Buf*)
 * @return (void)
 */
static void fill_places(const Json* m, Buf* out) {
    Str s              = json_text(m, "message");
    const Json* places = json_get(m, "placeholders");
    char want[128], have[128];
    for (size_t i = 0; i < s.n; i++) {
        size_t e = i + 1;
        while (s.p[i] == '$' && e < s.n &&
               (ch_alpha(s.p[e]) || ch_digit(s.p[e]) || s.p[e] == '_' || s.p[e] == '@'))
            e++;
        if (s.p[i] != '$' || e >= s.n || s.p[e] != '$' || e == i + 1) {
            buf_putc(out, s.p[i]);
            if (s.p[i] == '$' && e == i + 1 && e < s.n && s.p[e] == '$')
                buf_putc(out, s.p[++i]);
            continue;
        }
        const Str name = lower(str_sub(s, i + 1, e), want);
        const Json* p  = places ? places->child : NULL;
        while (p && !str_eq(lower(p->key, have), name))
            p = p->next;
        buf_puts(out, json_text(p, "content"));
        i = e;
    }
}

/**
 * Add the messages of one language that are not there yet.
 * @param p (const ExtPack*)
 * @param m (ExtManifest*)
 * @param language (Str)
 * @return (void)
 */
static void messages_read(const ExtPack* p, ExtManifest* m, Str language) {
    Arena a   = {0};
    Buf text  = {0};
    Str path  = arena_printf(&a, "_locales/" STR_FMT "/messages.json", STR_ARG(language));
    bool have = pack_read(p, path, &text) && text.n < MESSAGES_MAX;
    blank_comments(&text);
    const Json* all = have ? json_parse(&a, buf_str(&text)) : NULL;
    char name[128];
    for (const Json* x = all && all->type == JSON_OBJECT ? all->child : NULL; x; x = x->next) {
        Str key = lower(x->key, name);
        if (!key.n || map_has(&m->messages, key))
            continue;
        Buf b = {0};
        fill_places(x, &b);
        map_set(&m->messages, key, str_dupz(buf_str(&b)));
        buf_free(&b);
    }
    buf_free(&text);
    arena_free(&a);
}

/**
 * Append a message with its numbered places filled in; nothing when there is no such message.
 * @param messages (const Map*)
 * @param name (Str)
 * @param args (const Str*)
 * @param nargs (int)
 * @param out (Buf*)
 * @return (void)
 */
void manifest_message(const Map* messages, Str name, const Str* args, int nargs, Buf* out) {
    char key[128];
    const char* s = map_get(messages, lower(name, key));
    for (; s && *s; s++) {
        if (*s == '$' && s[1] >= '1' && s[1] <= '9') {
            const int k = *++s - '1';
            buf_puts(out, k < nargs ? args[k] : S(""));
        } else {
            s += *s == '$' && s[1] == '$';
            buf_putc(out, *s);
        }
    }
}

/**
 * Return a JSON text with the messages in place of their names.
 * @param m (const ExtManifest*)
 * @param s (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void localize(const ExtManifest* m, Str s, Buf* out) {
    for (;;) {
        ptrdiff_t at = str_find(s, S("__MSG_"));
        Str rest     = at < 0 ? (Str){0} : str_sub(s, (size_t)at + 6, s.n);
        ptrdiff_t to = str_find(rest, S("__"));
        if (at < 0 || to < 0) {
            buf_puts(out, s);
            return;
        }
        buf_puts(out, str_sub(s, 0, (size_t)at));
        Buf word = {0}, quoted = {0};
        manifest_message(&m->messages, str_sub(rest, 0, (size_t)to), NULL, 0, &word);
        json_quote(&quoted, buf_str(&word));
        buf_puts(out, str_sub(buf_str(&quoted), 1, quoted.n - 1));
        buf_free(&word);
        buf_free(&quoted);
        s = str_sub(rest, (size_t)to + 2, rest.n);
    }
}

/**
 * Collect the strings of a list, or a string that stands alone.
 * @param list (const Json*) may be NULL
 * @param out (ExtNames*)
 * @return (void)
 */
void names_read(const Json* list, ExtNames* out) {
    if (list && list->type == JSON_STRING)
        vec_push(out, list->text);
    for (const Json* x             = list && list->type == JSON_ARRAY ? list->child : NULL;
         x && out->n < LIST_MAX; x = x->next)
        if (x->type == JSON_STRING)
            vec_push(out, x->text);
}

/**
 * Collect the match patterns of a list; what is none matches nothing.
 * @param list (const Json*) may be NULL
 * @param out (ExtPatterns*)
 * @return (void)
 */
void patterns_read(const Json* list, ExtPatterns* out) {
    ExtPattern p;
    for (const Json* x             = list && list->type == JSON_ARRAY ? list->child : NULL;
         x && out->n < LIST_MAX; x = x->next)
        if (x->type == JSON_STRING && pattern_parse(x->text, &p))
            vec_push(out, p);
}

/**
 * Return a member of an object by either of two names.
 * @param j (const Json*)
 * @param a (const char*)
 * @param b (const char*)
 * @return (const Json*)
 */
static const Json* either(const Json* j, const char* a, const char* b) {
    const Json* v = json_get(j, a);
    return v ? v : json_get(j, b);
}

/**
 * Read a content script.
 * @param a (Arena*) kept as long as the script
 * @param j (const Json*)
 * @param out (ExtScript*)
 * @return (void)
 */
void script_read(Arena* a, const Json* j, ExtScript* out) {
    UNUSED(a);
    *out = (ExtScript){.id          = json_text(j, "id"),
                       .all_frames  = json_true(j, "all_frames") || json_true(j, "allFrames"),
                       .about_blank = json_true(j, "match_about_blank") ||
                                      json_true(j, "matchAboutBlank") ||
                                      json_true(j, "match_origin_as_fallback") ||
                                      json_true(j, "matchOriginAsFallback"),
                       .main_world  = str_eq(json_text(j, "world"), S("MAIN")),
                       .user_css    = str_ieq(json_text(j, "cssOrigin"), S("user")) ||
                                      str_ieq(json_text(j, "css_origin"), S("user"))};
    patterns_read(json_get(j, "matches"), &out->matches);
    patterns_read(either(j, "exclude_matches", "excludeMatches"), &out->excludes);
    names_read(json_get(j, "include_globs"), &out->globs);
    names_read(json_get(j, "exclude_globs"), &out->not_globs);
    names_read(json_get(j, "js"), &out->js);
    names_read(json_get(j, "css"), &out->css);
    const Json* at = either(j, "run_at", "runAt");
    Str when       = at && at->type == JSON_STRING ? at->text : S("");
    out->run_at    = str_eq(when, S("document_start")) ? RUN_START
                     : str_eq(when, S("document_end")) ? RUN_END
                                                       : RUN_IDLE;
}

/**
 * Free what a content script holds.
 * @param s (ExtScript*)
 * @return (void)
 */
void script_free(ExtScript* s) {
    vec_free(&s->matches);
    vec_free(&s->excludes);
    vec_free(&s->globs);
    vec_free(&s->not_globs);
    vec_free(&s->js);
    vec_free(&s->css);
}

/**
 * Sort the entries of a list of permissions into those with a name and hosts.
 * @param list (const Json*)
 * @param perms (u64*)
 * @param hosts (ExtPatterns*)
 * @param unknown (ExtNames*) or NULL
 * @return (void)
 */
static void permissions_read(const Json* list, u64* perms, ExtPatterns* hosts, ExtNames* unknown) {
    ExtNames all = {0};
    names_read(list, &all);
    for (size_t i = 0; i < all.n; i++) {
        ExtPattern p;
        const ExtPerm k = perm_named(all.p[i]);
        if (k < EP__N)
            *perms |= 1ull << k;
        else if (pattern_parse(all.p[i], &p))
            vec_push(hosts, p);
        else if (unknown && str_find(all.p[i], S("://")) < 0)
            vec_push(unknown, all.p[i]);
    }
    vec_free(&all);
}

/**
 * Read what runs in the background.
 * @param m (ExtManifest*)
 * @return (void)
 */
static void background_read(ExtManifest* m) {
    const Json* b = json_get(m->json, "background");
    if (m->version >= 3)
        m->worker = rooted(json_text(b, "service_worker"));
    m->module = str_eq(json_text(b, "type"), S("module"));
    if (!m->worker.n) {
        m->back_page = rooted(json_text(b, "page"));
        names_read(json_get(b, "scripts"), &m->back_scripts);
    }
    m->has_back = m->worker.n || m->back_page.n || m->back_scripts.n;
}

/**
 * Return what the suggested keys of a manifest call this system.
 * @return (const char*) "mac", "windows", "linux" or "android"
 */
const char* ext_system(void) {
    if (os_brand.meta_keys)
        return "mac";
    if (os_brand.mobile)
        return "android";
    return strcmp(os_brand.hint, "Windows") ? "linux" : "windows";
}

/**
 * Read the button, the options, the shortcuts and the rule files.
 * @param m (ExtManifest*)
 * @return (void)
 */
static void surface_read(ExtManifest* m) {
    const Json* j = m->json;
    const Json* b =
        m->version >= 3 ? json_get(j, "action") : either(j, "browser_action", "page_action");
    m->action       = b != NULL;
    m->popup        = rooted(json_text(b, "default_popup"));
    m->title        = json_text(b, "default_title");
    m->action_icons = json_get(b, "default_icon");
    m->icons        = json_get(j, "icons");
    m->options      = rooted(json_text(json_get(j, "options_ui"), "page"));
    if (!m->options.n)
        m->options = rooted(json_text(j, "options_page"));
    const Json* list = json_get(j, "commands");
    for (const Json* c               = list && list->type == JSON_OBJECT ? list->child : NULL;
         c && m->commands.n < 100; c = c->next) {
        const Json* keys = json_get(c, "suggested_key");
        Str key          = json_text(keys, ext_system());
        if (!key.n)
            key = keys && keys->type == JSON_STRING ? keys->text : json_text(keys, "default");
        vec_push(&m->commands, (ExtCommand){c->key, key, json_text(c, "description")});
    }
    list = json_get(json_get(j, "declarative_net_request"), "rule_resources");
    for (const Json* r               = list && list->type == JSON_ARRAY ? list->child : NULL;
         r && m->rulesets.n < 200; r = r->next)
        vec_push(&m->rulesets, (ExtRuleset){json_text(r, "id"), rooted(json_text(r, "path")),
                                            json_true(r, "enabled")});
}

/**
 * Read the files that pages may use, and the policies.
 * @param m (ExtManifest*)
 * @return (void)
 */
static void policy_read(ExtManifest* m) {
    const Json* shared = json_get(m->json, "web_accessible_resources");
    const Json* list   = shared && shared->type == JSON_ARRAY ? shared->child : NULL;
    if (list && list->type == JSON_STRING) {
        ExtShare all = {0};
        ExtPattern p;
        names_read(shared, &all.files);
        pattern_parse(S("<all_urls>"), &p);
        vec_push(&all.matches, p);
        vec_push(&m->shares, all);
    }
    for (; list && m->shares.n < 200; list = list->next) {
        ExtShare s = {0};
        if (list->type != JSON_OBJECT)
            continue;
        names_read(json_get(list, "resources"), &s.files);
        patterns_read(json_get(list, "matches"), &s.matches);
        vec_push(&m->shares, s);
    }
    const Json* csp = json_get(m->json, "content_security_policy");
    m->csp = csp && csp->type == JSON_STRING ? csp->text : json_text(csp, "extension_pages");
    if (!m->csp.n)
        m->csp = S("script-src 'self'; object-src 'self'");
    m->sandbox_csp = json_text(csp, "sandbox");
    if (!m->sandbox_csp.n)
        m->sandbox_csp = S("sandbox allow-scripts allow-forms allow-popups allow-modals; "
                           "script-src 'self' 'unsafe-inline' 'unsafe-eval'; child-src 'self'");
    names_read(json_get(json_get(m->json, "sandbox"), "pages"), &m->sandboxed);
}

/**
 * Read the texts of an extension in the language of the user and put them into the manifest.
 * @param p (const ExtPack*)
 * @param id (const char*)
 * @param raw (Buf*) the manifest as it is in the package
 * @param m (ExtManifest*) gets text
 * @return (bool) false when the manifest is not valid JSON
 */
static bool texts_read(const ExtPack* p, const char* id, Buf* raw, ExtManifest* m) {
    static const Str fixed[][2] = {{S("@@ui_locale"), S("en_US")},
                                   {S("@@bidi_dir"), S("ltr")},
                                   {S("@@bidi_reversed_dir"), S("rtl")},
                                   {S("@@bidi_start_edge"), S("left")},
                                   {S("@@bidi_end_edge"), S("right")}};
    blank_comments(raw);
    Str s           = buf_str(raw);
    s               = str_starts(s, S("\xEF\xBB\xBF")) ? str_sub(s, 3, s.n) : s;
    Arena a         = {0};
    const Json* j   = json_parse(&a, s);
    Str other       = json_text(j, "default_locale");
    const bool good = j && j->type == JSON_OBJECT;
    map_set(&m->messages, S("@@extension_id"), str_dupz(str_c(id)));
    for (size_t i = 0; i < ARRAY_LEN(fixed); i++)
        map_set(&m->messages, fixed[i][0], str_dupz(fixed[i][1]));
    if (good && other.n && str_find_ch(other, '/') < 0) {
        messages_read(p, m, S("en_US"));
        messages_read(p, m, S("en"));
        messages_read(p, m, other);
    }
    arena_free(&a);
    Buf b = {0};
    if (good)
        localize(m, s, &b);
    m->text = arena_str(&m->a, buf_str(&b));
    buf_free(&b);
    return good;
}

/**
 * Read the manifest of a package.
 * @param p (const ExtPack*)
 * @param id (const char*)
 * @param m (ExtManifest*) overwritten; to be freed when this returns true
 * @param why (const char**) gets what is wrong, in words for the user
 * @return (bool)
 */
bool manifest_read(const ExtPack* p, const char* id, ExtManifest* m, const char** why) {
    *m      = (ExtManifest){0};
    *why    = NULL;
    Buf raw = {0};
    if (!pack_read(p, S("manifest.json"), &raw) || raw.n > MANIFEST_MAX ||
        !texts_read(p, id, &raw, m) || !(m->json = json_parse(&m->a, m->text)))
        *why = "Its description, manifest.json, is damaged.";
    buf_free(&raw);
    m->version = (int)CLAMP(json_num(m->json, "manifest_version", 0), 0, 9);
    m->name    = json_text(m->json, "name");
    m->number  = json_text(m->json, "version");
    m->about   = json_text(m->json, "description");
    m->home    = json_text(m->json, "homepage_url");
    if (!*why && json_get(m->json, "theme"))
        *why = "This is a theme and not an extension.";
    else if (!*why && m->version != 2 && m->version != 3)
        *why = "It is written for a version of extensions that this browser does not know.";
    else if (!*why && (!m->name.n || !m->number.n))
        *why = "It has no name or no version.";
    if (*why) {
        manifest_free(m);
        return false;
    }
    const Json* j = m->json;
    permissions_read(json_get(j, "permissions"), &m->perms, &m->hosts, &m->unknown);
    permissions_read(json_get(j, "host_permissions"), &m->perms, &m->hosts, NULL);
    permissions_read(json_get(j, "optional_permissions"), &m->optional, &m->optional_hosts, NULL);
    permissions_read(json_get(j, "optional_host_permissions"), &m->optional, &m->optional_hosts,
                     NULL);
    const Json* list = json_get(j, "content_scripts");
    for (const Json* s              = list && list->type == JSON_ARRAY ? list->child : NULL;
         s && m->scripts.n < 500; s = s->next) {
        ExtScript x;
        script_read(&m->a, s, &x);
        vec_push(&m->scripts, x);
    }
    background_read(m);
    surface_read(m);
    policy_read(m);
    return true;
}

/**
 * Free a manifest.
 * @param m (ExtManifest*)
 * @return (void)
 */
void manifest_free(ExtManifest* m) {
    for (size_t i = 0; i < m->scripts.n; i++)
        script_free(&m->scripts.p[i]);
    for (size_t i = 0; i < m->shares.n; i++) {
        vec_free(&m->shares.p[i].files);
        vec_free(&m->shares.p[i].matches);
    }
    for (size_t i = 0; i < m->messages.cap; i++)
        if (m->messages.ents[i].used)
            free(m->messages.ents[i].val);
    map_free(&m->messages);
    vec_free(&m->scripts);
    vec_free(&m->shares);
    vec_free(&m->commands);
    vec_free(&m->rulesets);
    vec_free(&m->unknown);
    vec_free(&m->hosts);
    vec_free(&m->optional_hosts);
    vec_free(&m->back_scripts);
    vec_free(&m->sandboxed);
    arena_free(&m->a);
    *m = (ExtManifest){0};
}

/**
 * Return the path of the icon that fits a size best: the smallest that is not smaller, or the
 * largest.
 * @param icons (const Json*) an object by size, or one path; may be NULL
 * @param size (int) in pixels
 * @return (Str) or empty
 */
Str manifest_icon(const Json* icons, int size) {
    if (icons && icons->type == JSON_STRING)
        return rooted(icons->text);
    Str best = {0};
    int have = 0;
    for (const Json* x = icons && icons->type == JSON_OBJECT ? icons->child : NULL; x;
         x             = x->next) {
        char z[12] = {0};
        memcpy(z, x->key.p, MIN(x->key.n, sizeof z - 1));
        const int px = atoi(z);
        if (x->type != JSON_STRING || px <= 0 ||
            (have && (have >= size ? px < size || px > have : px < have)))
            continue;
        best = x->text;
        have = px;
    }
    return rooted(best);
}

/**
 * Take a reference.
 * @param s (ExtShared*)
 * @return (ExtShared*)
 */
ExtShared* shared_ref(ExtShared* s) {
    atomic_fetch_add(&s->refs, 1);
    return s;
}

/**
 * Drop a reference; the last one frees it. Safe on any thread.
 * @param s (ExtShared*) may be NULL
 * @return (void)
 */
void shared_unref(ExtShared* s) {
    if (!s || atomic_fetch_sub(&s->refs, 1) != 1)
        return;
    manifest_free(&s->m);
    free(s);
}
