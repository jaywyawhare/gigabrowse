#include "fetch.h"
#include "json.h"
#include "regexp.h"
#include "unicode.h"

enum {
    C_PROTOCOL,
    C_USERNAME,
    C_PASSWORD,
    C_HOSTNAME,
    C_PORT,
    C_PATHNAME,
    C_SEARCH,
    C_HASH,
    NC,
    C_BASE = NC
};

static const char* const comp_names[NC] = {"protocol", "username", "password", "hostname",
                                           "port",     "pathname", "search",   "hash"};
static const u16 init_keys[NC + 1]      = {
    WD_URLPatternInit_protocol, WD_URLPatternInit_username, WD_URLPatternInit_password,
    WD_URLPatternInit_hostname, WD_URLPatternInit_port,     WD_URLPatternInit_pathname,
    WD_URLPatternInit_search,   WD_URLPatternInit_hash,     WD_URLPatternInit_baseURL};

typedef struct Comp {
    Str pattern, source;
    bool icase;
    Regexp* re;
    VEC(Str) names;
    bool groups;
} Comp;

typedef struct Pat {
    WebObj o;
    Comp c[NC];
} Pat;

/**
 * Free the compiled components of a URLPattern.
 * @param rt (JSRuntime*)
 * @param p (void*)
 * @return (void)
 */
static void pat_free(JSRuntime* rt, void* p) {
    for (int i = 0; i < NC; i++) {
        Comp* c = &((Pat*)p)->c[i];
        free((char*)c->pattern.p);
        free((char*)c->source.p);
        re_free(c->re);
        for (size_t k = 0; k < c->names.n; k++)
            free((char*)c->names.p[k].p);
        vec_free(&c->names);
    }
}

WEB_CLASS(URLPattern, .finalize = pat_free);
#define PAT ((Pat*)w->self)

enum { T_OPEN, T_CLOSE, T_REGEXP, T_NAME, T_CHAR, T_ESC, T_MOD, T_STAR, T_END, T_BAD };

typedef struct Tok {
    int type;
    size_t at;
    Str v;
} Tok;

typedef struct Toks {
    VEC(Tok) t;
    const char* err;
} Toks;

/**
 * Return true if c may start (first) or continue a group name.
 * @param c (u32)
 * @param first (bool)
 * @return (bool)
 */
static bool name_cp(u32 c, bool first) {
    return first ? uc_id_start(c) || c == '$' || c == '_'
                 : uc_id_continue(c) || c == '$' || c == 0x200C || c == 0x200D;
}

/**
 * Find the end of a regular expression group.
 * @param p (const char*)
 * @param end (const char*)
 * @param bad (const char**)
 * @return (const char*) behind the closing parenthesis, NULL with the reason in *bad
 */
static const char* regexp_end(const char* p, const char* end, const char** bad) {
    const char* q = p;
    int depth     = 1;
    for (; q < end && depth; q++) {
        if ((u8)*q >= 0x80) {
            *bad = "a non-ASCII character in a regular expression group";
            return NULL;
        }
        if (q == p && *q == '?') {
            *bad = "a group starting with '?'";
            return NULL;
        }
        if (*q == '\\') {
            if (++q == end || (u8)*q >= 0x80) {
                *bad = "a bad escape in a regular expression group";
                return NULL;
            }
        } else if (*q == ')')
            depth--;
        else if (*q == '(') {
            depth++;
            if (q + 1 == end || q[1] != '?') {
                *bad = "a capturing group in a regular expression group";
                return NULL;
            }
        }
    }
    if (depth)
        *bad = "an unbalanced regular expression group";
    else if (q - p < 2)
        *bad = "an empty regular expression group";
    return *bad ? NULL : q;
}

/**
 * Return the end of the group name that starts at p, p itself if there is none.
 * @param p (const char*)
 * @param end (const char*)
 * @return (const char*)
 */
static const char* name_end(const char* p, const char* end) {
    const char* q = p;
    while (q < end) {
        const char* n = q;
        if (!name_cp(utf8_next(&n, end), q == p))
            break;
        q = n;
    }
    return q;
}

/**
 * Read the token at *at, which must not be the end, and move *at behind it.
 * @param at (const char**)
 * @param end (const char*)
 * @param bad (const char**)
 * @return (Tok) of type T_BAD with the reason in *bad if it is malformed
 */
static Tok next_token(const char** at, const char* end, const char** bad) {
    const char *s = *at, *q;
    u32 c         = utf8_next(at, end);
    Tok t         = {.type = T_CHAR, .v = str_n(s, (size_t)(*at - s))};
    switch (c) {
    case '*':
        t.type = T_STAR;
        break;
    case '+':
    case '?':
        t.type = T_MOD;
        break;
    case '{':
        t.type = T_OPEN;
        break;
    case '}':
        t.type = T_CLOSE;
        break;
    case '\\':
        q = *at;
        if (q == end) {
            *bad = "a trailing backslash";
            break;
        }
        utf8_next(at, end);
        t.type = T_ESC;
        t.v    = str_n(q, (size_t)(*at - q));
        break;
    case ':':
        q = name_end(*at, end);
        if (q == *at) {
            *bad = "a missing group name";
            break;
        }
        t.type = T_NAME;
        t.v    = str_n(*at, (size_t)(q - *at));
        *at    = q;
        break;
    case '(':
        q = regexp_end(*at, end, bad);
        if (!q)
            break;
        t.type = T_REGEXP;
        t.v    = str_n(*at, (size_t)(q - *at - 1));
        *at    = q;
        break;
    }
    if (*bad)
        t.type = T_BAD;
    return t;
}

/**
 * Split a pattern into tokens that point into it; lenient keeps malformed ones as T_BAD tokens.
 * @param in (Str)
 * @param lenient (bool)
 * @param out (Toks*)
 * @return (void)
 */
static void tokenize(Str in, bool lenient, Toks* out) {
    const char* end = in.p + in.n;
    for (const char* p = in.p; p < end && !out->err;) {
        const char* bad = NULL;
        size_t at       = (size_t)(p - in.p);
        Tok t           = next_token(&p, end, &bad);
        t.at            = at;
        if (!lenient)
            out->err = bad;
        vec_push(&out->t, t);
    }
    vec_push(&out->t, ((Tok){T_END, in.n, S("")}));
}

/**
 * Set one part of u to v and append its canonical form; false if the setter refused it.
 * @param u (Url*)
 * @param part (UrlPart)
 * @param v (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool take_part(Url* u, UrlPart part, Str v, Buf* out) {
    bool ok = url_set(u, part, v);
    if (ok)
        buf_puts(out, part == URL_USERNAME   ? u->username
                      : part == URL_PASSWORD ? u->password
                      : part == URL_HOSTNAME ? u->host
                      : part == URL_PATHNAME ? u->path
                      : part == URL_SEARCH   ? u->query
                                             : u->fragment);
    return ok;
}

enum { AS_OPAQUE = NC, AS_IPV6 };

/**
 * Append the canonical form of a protocol.
 * @param v (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool canon_protocol(Str v, Buf* out) {
    Buf t = {0};
    Url u;
    buf_puts(&t, v);
    buf_puts(&t, S("://dummy.invalid/"));
    bool ok = str_find_ch(v, ':') < 0 && url_parse(buf_str(&t), NULL, &u);
    if (ok) {
        buf_puts(out, u.scheme);
        url_free(&u);
    }
    buf_free(&t);
    return ok;
}

/**
 * Append part of an IPv6 host name in lower case; false for a character that it cannot have.
 * @param v (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool canon_ipv6(Str v, Buf* out) {
    for (size_t i = 0; i < v.n; i++) {
        char c = v.p[i];
        if (ch_hex(c) < 0 && c != '[' && c != ']' && c != ':')
            return false;
        buf_putc(out, (char)ch_lower(c));
    }
    return true;
}

/**
 * Append the canonical form of a port, nothing if it is the default one of the protocol.
 * @param v (Str)
 * @param protocol (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool canon_port(Str v, Str protocol, Buf* out) {
    i32 n = 0;
    for (size_t i = 0; i < v.n; i++)
        if (!ch_digit(v.p[i]) || (n = n * 10 + (v.p[i] - '0')) > 65535)
            return false;
    Buf t = {0};
    Url u;
    buf_puts(&t, protocol.n ? protocol : S("dummy"));
    buf_printf(&t, "://dummy.invalid:%d/", n);
    bool ok = url_parse(buf_str(&t), NULL, &u);
    if (ok) {
        if (u.port >= 0)
            buf_printf(out, "%d", u.port);
        url_free(&u);
    }
    buf_free(&t);
    return ok;
}

/**
 * Append the canonical form of an opaque path.
 * @param v (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool canon_opaque(Str v, Buf* out) {
    Buf t = {0};
    Url u;
    buf_puts(&t, S("data:"));
    for (size_t i = 0; i < v.n; i++)
        if (v.p[i] == '?')
            buf_puts(&t, S("%3F"));
        else if (v.p[i] == '#')
            buf_puts(&t, S("%23"));
        else
            buf_putc(&t, v.p[i]);
    bool ok = url_parse(buf_str(&t), NULL, &u);
    if (ok) {
        buf_puts(out, u.path);
        url_free(&u);
    }
    buf_free(&t);
    return ok;
}

/**
 * Append the canonical form of a path.
 * @param u (Url*)
 * @param v (Str)
 * @param out (Buf*)
 * @return (bool)
 */
static bool canon_path(Url* u, Str v, Buf* out) {
    if (v.p[0] == '/')
        return take_part(u, URL_PATHNAME, v, out);
    Buf t     = {0};
    size_t at = out->n;
    buf_puts(&t, S("/-"));
    buf_puts(&t, v);
    bool ok = take_part(u, URL_PATHNAME, buf_str(&t), out);
    if (ok) {
        size_t n = MIN(out->n - at, 2);
        memmove(out->p + at, out->p + at + n, out->n - at - n);
        out->n -= n;
    }
    buf_free(&t);
    return ok;
}

/**
 * Return true if v has a character that would end the host name in a URL.
 * @param v (Str)
 * @return (bool)
 */
static bool leaves_host(Str v) {
    for (size_t i = 0; i < v.n; i++)
        if (strchr("/?#\\@", v.p[i]) || (v.p[i] == ':' && v.p[0] != '['))
            return true;
    return false;
}

/**
 * Append the canonical form of a component value; what is a component, AS_IPV6 or AS_OPAQUE.
 * @param what (int)
 * @param v (Str)
 * @param protocol (Str)
 * @param out (Buf*)
 * @return (bool) false if v is invalid; out may have a part of it then
 */
static bool canon(int what, Str v, Str protocol, Buf* out) {
    static const UrlPart parts[NC] = {0, URL_USERNAME, URL_PASSWORD, URL_HOSTNAME,
                                      0, URL_PATHNAME, URL_SEARCH,   URL_HASH};
    if (!v.n)
        return true;
    if (what == C_PROTOCOL)
        return canon_protocol(v, out);
    if (what == AS_IPV6)
        return canon_ipv6(v, out);
    if (what == C_PORT)
        return canon_port(v, protocol, out);
    if (what == AS_OPAQUE)
        return canon_opaque(v, out);
    Url u;
    if ((what == C_HOSTNAME && leaves_host(v)) || !url_parse(S("https://dummy.invalid/"), NULL, &u))
        return false;
    bool ok = what == C_PATHNAME ? canon_path(&u, v, out) : take_part(&u, parts[what], v, out);
    url_free(&u);
    return ok;
}

enum { P_FIXED, P_REGEXP, P_SEGMENT, P_FULL };

typedef struct Part {
    u8 type;
    char mod;
    Str value, name, prefix, suffix;
} Part;

typedef struct Parser {
    Arena* ar;
    Toks t;
    size_t i;
    VEC(Part) parts;
    Buf fixed;
    int enc;
    char delim, prefix;
    int next_name;
    const char* err;
    Map names;
} Parser;

/**
 * Consume and return the next token if it has this type, else NULL.
 * @param p (Parser*)
 * @param type (int)
 * @return (Tok*)
 */
static Tok* try_tok(Parser* p, int type) {
    Tok* t = &p->t.t.p[p->i];
    if (t->type != type || type == T_END)
        return NULL;
    p->i++;
    return t;
}

/**
 * Return the canonical form of a fixed text in the arena; sets p->err if it is invalid.
 * @param p (Parser*)
 * @param v (Str)
 * @return (Str)
 */
static Str encode(Parser* p, Str v) {
    Buf b = {0};
    if (!canon(p->enc, v, S(""), &b) && !p->err)
        p->err = "an invalid component value";
    Str s = b.n ? arena_str(p->ar, buf_str(&b)) : S("");
    buf_free(&b);
    return s;
}

/**
 * Turn the collected fixed text into a part.
 * @param p (Parser*)
 * @return (void)
 */
static void flush_fixed(Parser* p) {
    if (!p->fixed.n)
        return;
    Str s      = arena_str(p->ar, buf_str(&p->fixed));
    p->fixed.n = 0;
    vec_push(&p->parts, ((Part){.type   = P_FIXED,
                                .value  = encode(p, s),
                                .name   = S(""),
                                .prefix = S(""),
                                .suffix = S("")}));
}

/**
 * Append the expression that matches up to the next delimiter.
 * @param p (const Parser*)
 * @param b (Buf*)
 * @return (void)
 */
static void segment_regex(const Parser* p, Buf* b) {
    buf_puts(b, S("[^"));
    if (p->delim) {
        buf_putc(b, '\\');
        buf_putc(b, p->delim);
    }
    buf_puts(b, S("]+?"));
}

/**
 * Add a part ("add a part"): fixed text, or a group with its prefix, suffix and modifier.
 * @param p (Parser*)
 * @param prefix (Str)
 * @param name (Tok*)
 * @param rw (Tok*)
 * @param suffix (Str)
 * @param mod (char)
 * @return (void)
 */
static void add_part(Parser* p, Str prefix, Tok* name, Tok* rw, Str suffix, char mod) {
    if (!name && !rw && !mod) {
        buf_puts(&p->fixed, prefix);
        return;
    }
    flush_fixed(p);
    if (!name && !rw) {
        if (prefix.n)
            vec_push(&p->parts, ((Part){.type   = P_FIXED,
                                        .mod    = mod,
                                        .value  = encode(p, prefix),
                                        .name   = S(""),
                                        .prefix = S(""),
                                        .suffix = S("")}));
        return;
    }
    Part t  = {.type = P_REGEXP, .mod = mod, .value = S("")};
    Buf seg = {0};
    segment_regex(p, &seg);
    if (!rw || (rw->type == T_REGEXP && str_eq(rw->v, buf_str(&seg))))
        t.type = P_SEGMENT;
    else if (rw->type == T_STAR || str_eq(rw->v, S(".*")))
        t.type = P_FULL;
    else
        t.value = rw->v;
    buf_free(&seg);
    if (name)
        t.name = name->v;
    else {
        char n[16];
        snprintf(n, sizeof n, "%d", p->next_name++);
        t.name = arena_str(p->ar, str_c(n));
    }
    if (map_has(&p->names, t.name)) {
        p->err = "a duplicate group name";
        return;
    }
    map_set(&p->names, t.name, p);
    t.prefix = encode(p, prefix);
    t.suffix = encode(p, suffix);
    vec_push(&p->parts, t);
}

/**
 * Consume an optional modifier and return it: one of ? + *, or 0.
 * @param p (Parser*)
 * @return (char)
 */
static char modifier(Parser* p) {
    Tok* t = try_tok(p, T_MOD);
    if (!t)
        t = try_tok(p, T_STAR);
    return t ? t->v.p[0] : 0;
}

/**
 * Consume a regular expression or, without a name, a wildcard; NULL if neither follows.
 * @param p (Parser*)
 * @param name (Tok*)
 * @return (Tok*)
 */
static Tok* regexp_or_star(Parser* p, Tok* name) {
    Tok* t = try_tok(p, T_REGEXP);
    return t || name ? t : try_tok(p, T_STAR);
}

/**
 * Consume plain and escaped characters and return them in the arena.
 * @param p (Parser*)
 * @return (Str)
 */
static Str take_text(Parser* p) {
    Buf b = {0};
    Tok* t;
    while ((t = try_tok(p, T_CHAR)) || (t = try_tok(p, T_ESC)))
        buf_puts(&b, t->v);
    Str s = b.n ? arena_str(p->ar, buf_str(&b)) : S("");
    buf_free(&b);
    return s;
}

/**
 * Parse a pattern string into p->parts; p->err tells what is wrong with it.
 * @param p (Parser*)
 * @param in (Str)
 * @return (void)
 */
static void parse_pattern(Parser* p, Str in) {
    tokenize(in, false, &p->t);
    p->err = p->t.err;
    while (!p->err && p->t.t.p[p->i].type != T_END) {
        Tok *c = try_tok(p, T_CHAR), *name = try_tok(p, T_NAME), *rw = regexp_or_star(p, name);
        if (name || rw) {
            Str prefix = c ? c->v : S("");
            if (prefix.n && !(prefix.n == 1 && prefix.p[0] == p->prefix)) {
                buf_puts(&p->fixed, prefix);
                prefix = S("");
            }
            flush_fixed(p);
            char m = modifier(p);
            add_part(p, prefix, name, rw, S(""), m);
            continue;
        }
        if (!c)
            c = try_tok(p, T_ESC);
        if (c) {
            buf_puts(&p->fixed, c->v);
            continue;
        }
        if (!try_tok(p, T_OPEN)) {
            p->err = "an unexpected character";
            break;
        }
        Str prefix = take_text(p);
        name       = try_tok(p, T_NAME);
        rw         = regexp_or_star(p, name);
        Str suffix = take_text(p);
        if (!try_tok(p, T_CLOSE)) {
            p->err = "an unclosed '{'";
            break;
        }
        char m = modifier(p);
        add_part(p, prefix, name, rw, suffix, m);
    }
    if (!p->err)
        flush_fixed(p);
}

/**
 * Append s with a backslash before each character of set.
 * @param s (Str)
 * @param set (const char*)
 * @param b (Buf*)
 * @return (void)
 */
static void escaped(Str s, const char* set, Buf* b) {
    for (size_t i = 0; i < s.n; i++) {
        if (s.p[i] && strchr(set, s.p[i]))
            buf_putc(b, '\\');
        buf_putc(b, s.p[i]);
    }
}

#define RE_SPECIAL ".+*?^${}()[]|/\\"
#define PAT_SPECIAL "+*?:{}()\\"

/**
 * Append a modifier, if there is one.
 * @param b (Buf*)
 * @param m (char)
 * @return (void)
 */
static void mod_out(Buf* b, char m) {
    if (m)
        buf_putc(b, m);
}

/**
 * Append the regular expression of the parts and collect the group names in c.
 * @param p (const Parser*)
 * @param b (Buf*)
 * @param c (Comp*)
 * @return (void)
 */
static void make_regexp(const Parser* p, Buf* b, Comp* c) {
    buf_putc(b, '^');
    for (size_t i = 0; i < p->parts.n; i++) {
        const Part* t = &p->parts.p[i];
        if (t->type == P_FIXED) {
            if (t->mod)
                buf_puts(b, S("(?:"));
            escaped(t->value, RE_SPECIAL, b);
            if (t->mod) {
                buf_putc(b, ')');
                buf_putc(b, t->mod);
            }
            continue;
        }
        vec_push(&c->names, ((Str){str_dupz(t->name), t->name.n}));
        Buf v = {0};
        if (t->type == P_SEGMENT)
            segment_regex(p, &v);
        else
            buf_puts(&v, t->type == P_FULL ? S(".*") : t->value);
        Str re    = buf_str(&v);
        bool many = t->mod == '*' || t->mod == '+';
        if (!t->prefix.n && !t->suffix.n) {
            buf_puts(b, many ? S("((?:") : S("("));
            buf_puts(b, re);
            buf_putc(b, ')');
            mod_out(b, t->mod);
            if (many)
                buf_putc(b, ')');
        } else {
            buf_puts(b, S("(?:"));
            escaped(t->prefix, RE_SPECIAL, b);
            buf_puts(b, many ? S("((?:") : S("("));
            buf_puts(b, re);
            buf_putc(b, ')');
            if (many) {
                buf_puts(b, S("(?:"));
                escaped(t->suffix, RE_SPECIAL, b);
                escaped(t->prefix, RE_SPECIAL, b);
                buf_puts(b, S("(?:"));
                buf_puts(b, re);
                buf_puts(b, S("))*)"));
            }
            escaped(t->suffix, RE_SPECIAL, b);
            buf_putc(b, ')');
            if (many) {
                if (t->mod == '*')
                    buf_putc(b, '?');
            } else
                mod_out(b, t->mod);
        }
        buf_free(&v);
    }
    buf_putc(b, '$');
}

/**
 * Return true if group i has to be written in braces, because it has a prefix or suffix of its own
 * or its neighbours would be read as a part of it.
 * @param p (const Parser*)
 * @param i (size_t)
 * @return (bool)
 */
static bool needs_braces(const Parser* p, size_t i) {
    const Part *t = &p->parts.p[i], *prev = i ? t - 1 : NULL,
               *next = i + 1 < p->parts.n ? t + 1 : NULL;
    if (t->suffix.n || (t->prefix.n && !(t->prefix.n == 1 && t->prefix.p[0] == p->prefix)))
        return true;
    bool custom = !ch_digit(t->name.p[0]);
    if (custom && t->type == P_SEGMENT && !t->mod && next && !next->prefix.n && !next->suffix.n) {
        if (next->type != P_FIXED) {
            if (ch_digit(next->name.p[0]))
                return true;
        } else if (next->value.n) {
            const char* q = next->value.p;
            if (name_cp(utf8_next(&q, q + next->value.n), false))
                return true;
        }
    }
    return !t->prefix.n && prev && prev->type == P_FIXED && prev->value.n && p->prefix &&
           prev->value.p[prev->value.n - 1] == p->prefix;
}

/**
 * Append the matcher of group i: its expression, a wildcard, or nothing for a named segment.
 * @param p (const Parser*)
 * @param i (size_t)
 * @param braces (bool)
 * @param b (Buf*)
 * @return (void)
 */
static void matcher_string(const Parser* p, size_t i, bool braces, Buf* b) {
    const Part *t = &p->parts.p[i], *prev = i ? t - 1 : NULL;
    bool custom = !ch_digit(t->name.p[0]);
    if (t->type == P_REGEXP) {
        buf_putc(b, '(');
        buf_puts(b, t->value);
        buf_putc(b, ')');
    } else if (t->type == P_SEGMENT && !custom) {
        buf_putc(b, '(');
        segment_regex(p, b);
        buf_putc(b, ')');
    } else if (t->type == P_FULL) {
        bool star =
            !custom && (!prev || prev->type == P_FIXED || prev->mod || braces || t->prefix.n);
        buf_puts(b, star ? S("*") : S("(.*)"));
    }
}

/**
 * Append the normalized pattern string of the parts ("generate a pattern string").
 * @param p (const Parser*)
 * @param b (Buf*)
 * @return (void)
 */
static void make_string(const Parser* p, Buf* b) {
    for (size_t i = 0; i < p->parts.n; i++) {
        const Part* t = &p->parts.p[i];
        bool fixed    = t->type == P_FIXED;
        bool braces   = fixed ? t->mod != 0 : needs_braces(p, i);
        if (braces)
            buf_putc(b, '{');
        if (fixed)
            escaped(t->value, PAT_SPECIAL, b);
        else {
            bool custom = !ch_digit(t->name.p[0]);
            escaped(t->prefix, PAT_SPECIAL, b);
            if (custom) {
                buf_putc(b, ':');
                buf_puts(b, t->name);
            }
            matcher_string(p, i, braces, b);
            if (t->type == P_SEGMENT && custom && t->suffix.n) {
                const char* q = t->suffix.p;
                if (name_cp(utf8_next(&q, q + t->suffix.n), false))
                    buf_putc(b, '\\');
            }
            escaped(t->suffix, PAT_SPECIAL, b);
        }
        if (braces)
            buf_putc(b, '}');
        mod_out(b, t->mod);
    }
}

/**
 * Compile one component pattern into c, which the caller frees; false = threw.
 * @param w (WCall*)
 * @param c (Comp*)
 * @param in (Str)
 * @param enc (int)
 * @param delim (char)
 * @param prefix (char)
 * @param icase (bool)
 * @return (bool)
 */
static bool compile(WCall* w, Comp* c, Str in, int enc, char delim, char prefix, bool icase) {
    Parser p = {.ar = &w->ar, .enc = enc, .delim = delim, .prefix = prefix};
    parse_pattern(&p, in);
    bool ok = !p.err;
    if (!ok)
        web_type_error(w, "Invalid pattern '" STR_FMT "': %s.", STR_ARG(in), p.err);
    else {
        Buf re = {0}, str = {0};
        const char* err = NULL;
        make_regexp(&p, &re, c);
        make_string(&p, &str);
        for (size_t i = 0; i < p.parts.n; i++)
            c->groups |= p.parts.p[i].type == P_REGEXP;
        c->pattern = (Str){str_dupz(buf_str(&str)), str.n};
        Str s      = buf_str(&re);
        c->source  = (Str){str_dupz(s), s.n};
        c->icase   = icase;
        u16* u     = xmalloc((utf8_to_utf16_len(s) + 1) * 2);
        c->re      = re_compile(u, utf8_to_utf16(s, u), RE_SETS | (icase ? RE_ICASE : 0), &err);
        free(u);
        if (!c->re) {
            ok = false;
            web_type_error(w, "Invalid regular expression in pattern '" STR_FMT "': %s.",
                           STR_ARG(in), err);
        }
        buf_free(&re);
        buf_free(&str);
    }
    vec_free(&p.t.t);
    vec_free(&p.parts);
    buf_free(&p.fixed);
    map_free(&p.names);
    return ok;
}

typedef struct Init {
    Str v[NC + 1];
} Init;

#define HAS(k) (in->v[k].p != NULL)

static const struct {
    const char* name;
    int port;
} specials[] = {{"http", 80}, {"https", 443}, {"ws", 80}, {"wss", 443}, {"ftp", 21}, {"file", -1}};

/**
 * Read the members of a URLPatternInit; the missing ones have a NULL pointer.
 * @param d (const WVal*)
 * @param in (Init*)
 * @return (void)
 */
static void init_from(const WVal* d, Init* in) {
    for (int i = 0; i <= NC; i++)
        in->v[i] = d[init_keys[i]].has ? d[init_keys[i]].s : (Str){0};
}

/**
 * Move the text of b to the arena of the call and free b.
 * @param w (WCall*)
 * @param b (Buf*)
 * @return (Str)
 */
static Str keep(WCall* w, Buf* b) {
    Str s = b->n ? arena_str(&w->ar, buf_str(b)) : S("");
    buf_free(b);
    return s;
}

/**
 * Return a component of the base URL, escaped if it becomes part of a pattern.
 * @param w (WCall*)
 * @param s (Str)
 * @param pattern (bool)
 * @return (Str)
 */
static Str base_part(WCall* w, Str s, bool pattern) {
    if (!s.p)
        s = S("");
    Buf b = {0};
    if (pattern)
        escaped(s, PAT_SPECIAL, &b);
    else
        buf_puts(&b, s);
    return keep(w, &b);
}

/**
 * Take over the components of the base URL that come before the first one that in has.
 * @param w (WCall*)
 * @param in (const Init*)
 * @param base (const Url*)
 * @param pattern (bool)
 * @param out (Init*)
 * @return (void)
 */
static void inherit_base(WCall* w, const Init* in, const Url* base, bool pattern, Init* out) {
    static const u8 order[] = {C_PROTOCOL, C_HOSTNAME, C_PORT, C_PATHNAME, C_SEARCH, C_HASH};
    char port[16]           = "";
    if (base->port >= 0)
        snprintf(port, sizeof port, "%d", base->port);
    Str parts[NC] = {base->scheme, base->username, base->password, base->host,
                     str_c(port),  base->path,     base->query,    base->fragment};
    bool origin   = HAS(C_PROTOCOL) || HAS(C_HOSTNAME) || HAS(C_PORT);
    if (!pattern && !origin && !HAS(C_USERNAME)) {
        out->v[C_USERNAME] = base_part(w, parts[C_USERNAME], false);
        if (!HAS(C_PASSWORD))
            out->v[C_PASSWORD] = base_part(w, parts[C_PASSWORD], false);
    }
    for (size_t i = 0; i < ARRAY_LEN(order) && !HAS(order[i]); i++)
        out->v[order[i]] = base_part(w, parts[order[i]], pattern);
}

/**
 * Resolve a relative path against the directory of the base URL; an absolute one stays.
 * @param w (WCall*)
 * @param base (const Url*)
 * @param v (Str)
 * @param pattern (bool)
 * @return (Str)
 */
static Str join_path(WCall* w, const Url* base, Str v, bool pattern) {
    bool escaped_root = pattern && v.n > 1 && (v.p[0] == '\\' || v.p[0] == '{') && v.p[1] == '/';
    if (base->opaque_path || escaped_root || (v.n && v.p[0] == '/'))
        return v;
    size_t cut = base->path.n;
    while (cut && base->path.p[cut - 1] != '/')
        cut--;
    if (!cut)
        return v;
    Buf b = {0};
    buf_puts(&b, base_part(w, str_sub(base->path, 0, cut), pattern));
    buf_puts(&b, v);
    return keep(w, &b);
}

/**
 * Return component k without the delimiter that the URL syntax puts next to it.
 * @param k (int)
 * @param v (Str)
 * @return (Str)
 */
static Str without_delimiter(int k, Str v) {
    if (k == C_PROTOCOL && v.n && v.p[v.n - 1] == ':')
        v.n--;
    if ((k == C_SEARCH && v.n && v.p[0] == '?') || (k == C_HASH && v.n && v.p[0] == '#'))
        v = str_sub(v, 1, v.n);
    return v;
}

/**
 * Return how a path is made canonical: as an opaque one unless it starts with a slash or the scheme
 * is missing or a special one.
 * @param protocol (Str)
 * @param path (Str)
 * @return (int) C_PATHNAME or AS_OPAQUE
 */
static int path_kind(Str protocol, Str path) {
    if (!protocol.n || (path.n && path.p[0] == '/'))
        return C_PATHNAME;
    for (size_t i = 0; i < ARRAY_LEN(specials); i++)
        if (str_eq(protocol, str_c(specials[i].name)))
            return C_PATHNAME;
    return AS_OPAQUE;
}

/**
 * "process a URLPatternInit": resolve in against its base URL.
 * @param w (WCall*)
 * @param in (const Init*)
 * @param pattern (bool)
 * @param out (Init*)
 * @return (bool) false if the base URL or a value is invalid
 */
static bool process(WCall* w, const Init* in, bool pattern, Init* out) {
    Url base      = {0};
    bool has_base = HAS(C_BASE), ok = true;
    if (has_base) {
        if (!url_parse(in->v[C_BASE], NULL, &base))
            return false;
        inherit_base(w, in, &base, pattern, out);
    }
    for (int k = 0; k < NC && ok; k++) {
        if (!HAS(k))
            continue;
        Str v = without_delimiter(k, in->v[k]);
        if (k == C_PATHNAME && has_base)
            v = join_path(w, &base, v, pattern);
        if (!pattern) {
            Buf b        = {0};
            Str protocol = out->v[C_PROTOCOL].p ? out->v[C_PROTOCOL] : S("");
            ok           = canon(k == C_PATHNAME ? path_kind(protocol, v) : k, v, protocol, &b);
            v            = keep(w, &b);
        }
        out->v[k] = v;
    }
    if (has_base)
        url_free(&base);
    return ok;
}

#undef HAS

/**
 * Callback of the matcher: true when the script has to stop.
 * @param cx (void*)
 * @return (bool)
 */
static bool stops(void* cx) { return !js_go_on(cx); }

/**
 * Match a component; caps gets the groups, *units the UTF-16 text, which the caller frees.
 * @param cx (JSContext*)
 * @param c (const Comp*)
 * @param in (Str)
 * @param caps (i32*)
 * @param units (u16**)
 * @return (bool) false also when the script was stopped: see js_stopped
 */
static bool re_test(JSContext* cx, const Comp* c, Str in, i32* caps, u16** units) {
    u16* u   = xmalloc((utf8_to_utf16_len(in) + 1) * 2);
    size_t n = utf8_to_utf16(in, u);
    bool ok  = re_exec(c->re, u, 2, n, 0, caps, stops, cx) == 1;
    if (units && ok)
        *units = u;
    else
        free(u);
    return ok;
}

/**
 * Return true if the component matches the whole input.
 * @param cx (JSContext*)
 * @param c (const Comp*)
 * @param in (Str)
 * @return (bool)
 */
static bool matches(JSContext* cx, const Comp* c, Str in) {
    i32* caps = xmalloc(sizeof(i32) * 2 * (size_t)re_ngroups(c->re));
    bool r    = re_test(cx, c, in, caps, NULL);
    free(caps);
    return r;
}

/**
 * Return true if the protocol pattern matches a special scheme.
 * @param cx (JSContext*)
 * @param protocol (const Comp*)
 * @return (bool)
 */
static bool matches_special(JSContext* cx, const Comp* protocol) {
    for (size_t i = 0; i < ARRAY_LEN(specials); i++)
        if (matches(cx, protocol, str_c(specials[i].name)))
            return true;
    return false;
}

enum { ST_INIT = NC, ST_AUTHORITY, ST_DONE };

typedef struct Cons {
    WCall* w;
    Str in;
    Toks t;
    Init* out;
    size_t start, i, inc;
    int group, bracket, state;
    bool special, failed;
} Cons;

/**
 * Return true if token i is the plain, escaped or invalid character ch.
 * @param c (Cons*)
 * @param i (size_t)
 * @param ch (char)
 * @return (bool)
 */
static bool is_ch(Cons* c, size_t i, char ch) {
    Tok* t = &c->t.t.p[MIN(i, c->t.t.n - 1)];
    return (t->type == T_CHAR || t->type == T_ESC || t->type == T_BAD) && t->v.n == 1 &&
           t->v.p[0] == ch;
}

/**
 * Return true if the current token is a ? that starts the search and is no modifier.
 * @param c (Cons*)
 * @return (bool)
 */
static bool search_prefix(Cons* c) {
    if (is_ch(c, c->i, '?'))
        return true;
    if (c->t.t.p[c->i].type != T_MOD || c->t.t.p[c->i].v.p[0] != '?')
        return false;
    if (!c->i)
        return true;
    int p = c->t.t.p[c->i - 1].type;
    return p != T_NAME && p != T_REGEXP && p != T_CLOSE && p != T_STAR;
}

/**
 * End the current component, set the ones it implies to empty, and start component st.
 * @param c (Cons*)
 * @param st (int)
 * @param skip (size_t)
 * @return (void)
 */
static void change_state(Cons* c, int st, size_t skip) {
    if (c->state < NC) {
        size_t a = c->t.t.p[MIN(c->start, c->t.t.n - 1)].at, b = c->t.t.p[c->i].at;
        c->out->v[c->state] = arena_str(&c->w->ar, str_sub(c->in, MIN(a, b), b));
    }
    if (c->state != ST_INIT && st != ST_DONE) {
        int s        = c->state;
        bool early   = s == C_PROTOCOL || s == ST_AUTHORITY || s == C_USERNAME || s == C_PASSWORD,
             at_host = early || s == C_HOSTNAME || s == C_PORT;
        if (early && (st == C_PORT || st == C_PATHNAME || st == C_SEARCH || st == C_HASH) &&
            !c->out->v[C_HOSTNAME].p)
            c->out->v[C_HOSTNAME] = S("");
        if (at_host && (st == C_SEARCH || st == C_HASH) && !c->out->v[C_PATHNAME].p)
            c->out->v[C_PATHNAME] = c->special ? S("/") : S("");
        if ((at_host || s == C_PATHNAME) && st == C_HASH && !c->out->v[C_SEARCH].p)
            c->out->v[C_SEARCH] = S("");
    }
    c->state = st;
    c->i += skip;
    c->start = c->i;
    c->inc   = 0;
}

/**
 * Read the current component again as component st.
 * @param c (Cons*)
 * @param st (int)
 * @return (void)
 */
static void rewind_to(Cons* c, int st) {
    c->i     = c->start;
    c->inc   = 0;
    c->state = st;
}

/**
 * Return true if the current token is the colon after the protocol.
 * @param c (Cons*)
 * @return (bool)
 */
static bool protocol_suffix(Cons* c) { return is_ch(c, c->i, ':'); }

/**
 * Return true if two slashes follow the current token.
 * @param c (Cons*)
 * @return (bool)
 */
static bool two_slashes(Cons* c) { return is_ch(c, c->i + 1, '/') && is_ch(c, c->i + 2, '/'); }

/**
 * Handle the end of the string: a component whose start was not found yet is read again.
 * @param c (Cons*)
 * @return (bool) false when all is read
 */
static bool at_end(Cons* c) {
    if (c->state == ST_AUTHORITY) {
        rewind_to(c, C_HOSTNAME);
        return true;
    }
    if (c->state != ST_INIT) {
        change_state(c, ST_DONE, 0);
        return false;
    }
    rewind_to(c, C_HASH);
    if (is_ch(c, c->i, '#'))
        change_state(c, C_HASH, 1);
    else if (search_prefix(c)) {
        change_state(c, C_SEARCH, 1);
        c->out->v[C_HASH] = (Str){0};
    } else {
        c->state = ST_INIT;
        change_state(c, C_PATHNAME, 0);
    }
    return true;
}

/**
 * End the protocol; what follows depends on whether it matches a special scheme.
 * @param c (Cons*)
 * @return (void)
 */
static void end_protocol(Cons* c) {
    Str p   = str_sub(c->in, c->t.t.p[c->start].at, c->t.t.p[c->i].at);
    Pat tmp = {0};
    if (compile(c->w, &tmp.c[C_PROTOCOL], p, C_PROTOCOL, 0, 0, false))
        c->special = matches_special(c->w->cx, &tmp.c[C_PROTOCOL]);
    else
        c->failed = true;
    pat_free(NULL, &tmp);
    if (c->failed)
        return;
    if (two_slashes(c))
        change_state(c, ST_AUTHORITY, 3);
    else
        change_state(c, c->special ? ST_AUTHORITY : C_PATHNAME, 1);
}

/**
 * Start the path, search or hash if the current token does; none before the current component.
 * @param c (Cons*)
 * @return (void)
 */
static void enter_later(Cons* c) {
    if (c->state < C_PATHNAME && is_ch(c, c->i, '/'))
        change_state(c, C_PATHNAME, 0);
    else if (c->state < C_SEARCH && search_prefix(c))
        change_state(c, C_SEARCH, 1);
    else if (c->state < C_HASH && is_ch(c, c->i, '#'))
        change_state(c, C_HASH, 1);
}

/**
 * Look at the current token, which is outside of groups, and change the state if it is a delimiter.
 * @param c (Cons*)
 * @return (void)
 */
static void string_step(Cons* c) {
    switch (c->state) {
    case ST_INIT:
        if (protocol_suffix(c))
            rewind_to(c, C_PROTOCOL);
        return;
    case C_PROTOCOL:
        if (protocol_suffix(c))
            end_protocol(c);
        return;
    case ST_AUTHORITY:
        if (is_ch(c, c->i, '@'))
            rewind_to(c, C_USERNAME);
        else if (is_ch(c, c->i, '/') || search_prefix(c) || is_ch(c, c->i, '#'))
            rewind_to(c, C_HOSTNAME);
        return;
    case C_USERNAME:
        if (is_ch(c, c->i, ':'))
            change_state(c, C_PASSWORD, 1);
        else if (is_ch(c, c->i, '@'))
            change_state(c, C_HOSTNAME, 1);
        return;
    case C_PASSWORD:
        if (is_ch(c, c->i, '@'))
            change_state(c, C_HOSTNAME, 1);
        return;
    case C_HOSTNAME:
        if (is_ch(c, c->i, '['))
            c->bracket++;
        else if (is_ch(c, c->i, ']'))
            c->bracket--;
        else if (is_ch(c, c->i, ':') && !c->bracket)
            change_state(c, C_PORT, 1);
        else
            enter_later(c);
        return;
    default:
        enter_later(c);
    }
}

/**
 * Split a constructor string into its component patterns; false = threw.
 * @param w (WCall*)
 * @param in (Str)
 * @param out (Init*)
 * @return (bool)
 */
static bool parse_string(WCall* w, Str in, Init* out) {
    Cons c = {.w = w, .in = in, .out = out, .state = ST_INIT};
    tokenize(in, true, &c.t);
    for (; c.i < c.t.t.n && !c.failed; c.i += c.inc) {
        c.inc  = 1;
        int ty = c.t.t.p[c.i].type;
        if (ty == T_END) {
            if (!at_end(&c))
                break;
            continue;
        }
        if (ty == T_OPEN) {
            c.group++;
            continue;
        }
        if (c.group) {
            if (ty != T_CLOSE)
                continue;
            c.group--;
        }
        string_step(&c);
    }
    if (out->v[C_HOSTNAME].p && !out->v[C_PORT].p)
        out->v[C_PORT] = S("");
    vec_free(&c.t.t);
    return !c.failed;
}

/**
 * Read the first argument of the constructor, a string or a dictionary, and the base URL.
 * @param w (WCall*)
 * @param raw (Init*)
 * @return (bool) false = threw
 */
static bool ctor_input(WCall* w, Init* raw) {
    const WVal* in = &w->a[0];
    bool based     = w->overload == 0;
    if (in->kind != WT_USV && in->kind != WT_STR) {
        if (in->dict)
            init_from(in->dict, raw);
        if (based)
            web_type_error(w,
                           "Invalid second argument baseURL '" STR_FMT
                           "' provided with a URLPatternInit input. Use the "
                           "URLPatternInit.baseURL property instead.",
                           STR_ARG(w->a[1].s));
        return !based;
    }
    if (!parse_string(w, in->s, raw))
        return false;
    if (based)
        raw->v[C_BASE] = w->a[1].s;
    else if (!raw->v[C_PROTOCOL].p) {
        web_type_error(w,
                       "Relative constructor string '" STR_FMT
                       "' must have a base URL passed as the second argument.",
                       STR_ARG(in->s));
        return false;
    }
    return true;
}

/**
 * Compile all components of x; how the path is read depends on the protocol pattern.
 * @param w (WCall*)
 * @param x (Pat*)
 * @param v (const Str*)
 * @param icase (bool)
 * @return (bool) false = threw
 */
static bool compile_all(WCall* w, Pat* x, const Str* v, bool icase) {
    Str h   = v[C_HOSTNAME];
    bool v6 = h.n > 1 && (h.p[0] == '[' || ((h.p[0] == '{' || h.p[0] == '\\') && h.p[1] == '['));
    bool special = false;
    for (int i = 0; i < NC; i++) {
        int enc    = i;
        char delim = 0, prefix = 0;
        if (i == C_HOSTNAME) {
            delim = '.';
            if (v6)
                enc = AS_IPV6;
        } else if (i == C_PATHNAME) {
            if (special)
                delim = prefix = '/';
            else
                enc = AS_OPAQUE;
        }
        if (!compile(w, &x->c[i], v[i], enc, delim, prefix, icase && i >= C_PATHNAME))
            return false;
        if (i == C_PROTOCOL)
            special = matches_special(w->cx, &x->c[C_PROTOCOL]);
    }
    return true;
}

/**
 * Give the components that were not said their defaults, and compile all of them.
 * @param w (WCall*)
 * @param x (Pat*)
 * @param raw (const Init*)
 * @param icase (bool)
 * @return (bool) false = threw
 */
static bool build(WCall* w, Pat* x, const Init* raw, bool icase) {
    Init p = {0};
    if (!process(w, raw, true, &p)) {
        web_type_error(w, "Invalid baseURL '" STR_FMT "'.", STR_ARG(raw->v[C_BASE]));
        return false;
    }
    for (int i = 0; i < NC; i++)
        if (!p.v[i].p)
            p.v[i] = S("*");
    for (size_t i = 0; i < ARRAY_LEN(specials); i++) {
        char t[16];
        snprintf(t, sizeof t, "%d", specials[i].port);
        if (str_eq(p.v[C_PROTOCOL], str_c(specials[i].name)) && str_eq(p.v[C_PORT], str_c(t)))
            p.v[C_PORT] = S("");
    }
    return compile_all(w, x, p.v, icase);
}

WEB_CTOR(URLPattern) {
    const WVal* opt = &w->a[w->overload == 0 ? 2 : 1];
    Init raw        = {0};
    if (!ctor_input(w, &raw))
        return JS_EXCEPTION;
    Pat* x = web_obj_new_ctor(w, sizeof *x);
    if (!x)
        return JS_EXCEPTION;
    JSValue v  = x->o.self;
    bool icase = opt->dict && opt->dict[WD_URLPatternOptions_ignoreCase].b;
    return build(w, x, &raw, icase) && !js_has_exception(w->cx) ? v : JS_EXCEPTION;
}

/**
 * Lay out the components of a URL in the order of those of a pattern.
 * @param u (const Url*)
 * @param port (char[16]) room for the port
 * @param parts (Str*) NC of them
 * @return (void)
 */
static void url_parts(const Url* u, char port[16], Str* parts) {
    port[0] = 0;
    if (u->port >= 0)
        snprintf(port, 16, "%d", u->port);
    const Str all[NC] = {u->scheme,   u->username, u->password, u->host,
                         str_c(port), u->path,     u->query,    u->fragment};
    memcpy(parts, all, sizeof all);
}

/**
 * Split the URL to match into the components v, resolved against the base argument if given.
 * @param w (WCall*)
 * @param v (Init*)
 * @return (bool) false if a URL is invalid
 */
static bool match_url(WCall* w, Init* v) {
    const WVal *in = &w->a[0], *base = &w->a[1];
    Url b, u;
    bool has = base->has;
    if (has && !url_parse(base->s, NULL, &b))
        return false;
    bool ok = url_parse(in->s, has ? &b : NULL, &u);
    if (has)
        url_free(&b);
    if (!ok)
        return false;
    char port[16];
    Str parts[NC];
    url_parts(&u, port, parts);
    for (int i = 0; i < NC; i++)
        if (parts[i].n)
            v->v[i] = arena_str(&w->ar, parts[i]);
    url_free(&u);
    return true;
}

/**
 * Return a copy of the dictionary to match, as exec() reports it.
 * @param w (WCall*)
 * @param raw (const Init*)
 * @return (JSValue)
 */
static JSValue init_object(WCall* w, const Init* raw) {
    JSValue o = js_object(w->cx);
    for (int i = 0; i <= NC; i++)
        if (raw->v[i].p)
            js_define(w->cx, o, i == C_BASE ? S("baseURL") : str_c(comp_names[i]),
                      web_str(w->w, raw->v[i]), JS_WEC);
    return o;
}

/**
 * Return the URLPatternComponentResult of a matched component.
 * @param w (WCall*)
 * @param c (const Comp*)
 * @param in (Str)
 * @param u (const u16*)
 * @param caps (const i32*)
 * @return (JSValue)
 */
static JSValue comp_result(WCall* w, const Comp* c, Str in, const u16* u, const i32* caps) {
    JSContext* cx = w->cx;
    JSValue r = js_object(cx), g = js_object(cx);
    js_define(cx, r, S("input"), web_str(w->w, in), JS_WEC);
    js_define(cx, r, S("groups"), g, JS_WEC);
    for (size_t k = 0; k < c->names.n; k++) {
        const i32* m = caps + 2 * (k + 1);
        bool set     = (int)k + 1 < re_ngroups(c->re) && m[0] >= 0;
        js_define(cx, g, c->names.p[k],
                  set ? js_string16(cx, u + m[0], (size_t)(m[1] - m[0])) : JS_UNDEFINED, JS_WEC);
    }
    return r;
}

/**
 * Implement test() and, with exec, exec().
 * @param w (WCall*)
 * @param exec (bool)
 * @return (JSValue)
 */
static JSValue run(WCall* w, bool exec) {
    const WVal *in = &w->a[0], *base = &w->a[1];
    JSContext* cx = w->cx;
    Init v        = {0};
    bool ok, text = in->kind == WT_USV || in->kind == WT_STR;
    JSValue no = exec ? JS_NULL : JS_FALSE, inputs = exec ? js_array(cx, NULL, 0) : JS_UNDEFINED;
    for (int i = 0; i < NC; i++)
        v.v[i] = S("");
    if (text) {
        if (exec)
            js_array_push(cx, inputs, web_str(w->w, in->s));
        if (exec && base->has)
            js_array_push(cx, inputs, web_str(w->w, base->s));
        ok = match_url(w, &v);
    } else {
        if (base->has)
            return web_type_error(w,
                                  "Invalid second argument baseURL '" STR_FMT
                                  "' provided with a URLPatternInit input. Use the "
                                  "URLPatternInit.baseURL property instead.",
                                  STR_ARG(base->s));
        Init raw = {0};
        if (in->dict)
            init_from(in->dict, &raw);
        if (exec)
            js_array_push(cx, inputs, init_object(w, &raw));
        ok = process(w, &raw, false, &v);
    }
    if (!ok)
        return no;
    JSValue res = exec ? js_object(cx) : JS_TRUE;
    if (exec)
        js_define(cx, res, S("inputs"), inputs, JS_WEC);
    for (int i = 0; i < NC; i++) {
        const Comp* c = &PAT->c[i];
        i32* caps     = arena_alloc(&w->ar, sizeof(i32) * 2 * (size_t)re_ngroups(c->re));
        u16* u        = NULL;
        if (!re_test(cx, c, v.v[i], caps, exec ? &u : NULL))
            return js_has_exception(cx) ? JS_EXCEPTION : no;
        if (exec)
            js_define(cx, res, str_c(comp_names[i]), comp_result(w, c, v.v[i], u, caps), JS_WEC);
        free(u);
    }
    return res;
}

WEB_OP(URLPattern, test) { return run(w, false); }

WEB_OP(URLPattern, exec) { return run(w, true); }

WEB_GET(URLPattern, protocol) { return web_str(w->w, PAT->c[C_PROTOCOL].pattern); }

WEB_GET(URLPattern, username) { return web_str(w->w, PAT->c[C_USERNAME].pattern); }

WEB_GET(URLPattern, password) { return web_str(w->w, PAT->c[C_PASSWORD].pattern); }

WEB_GET(URLPattern, hostname) { return web_str(w->w, PAT->c[C_HOSTNAME].pattern); }

WEB_GET(URLPattern, port) { return web_str(w->w, PAT->c[C_PORT].pattern); }

WEB_GET(URLPattern, pathname) { return web_str(w->w, PAT->c[C_PATHNAME].pattern); }

WEB_GET(URLPattern, search) { return web_str(w->w, PAT->c[C_SEARCH].pattern); }

WEB_GET(URLPattern, hash) { return web_str(w->w, PAT->c[C_HASH].pattern); }

WEB_GET(URLPattern, hasRegExpGroups) {
    for (int i = 0; i < NC; i++)
        if (PAT->c[i].groups)
            return JS_TRUE;
    return JS_FALSE;
}

/**
 * Write a URLPatternCompatible as JSON that web_pattern_fits reads.
 * @param w (WCall*)
 * @param in (const WVal*)
 * @param base (Str) for what has none of its own
 * @param out (Buf*)
 * @return (bool) false = threw
 */
bool web_pattern_put(WCall* w, const WVal* in, Str base, Buf* out) {
    Pat made = {0}, *x = in->kind == WT_IFACE ? web_unwrap(in->v, WI_URLPattern) : NULL;
    bool text = in->kind == WT_USV || in->kind == WT_STR, ok = true;
    if (!x) {
        Init raw = {0};
        x        = &made;
        if (text)
            ok = parse_string(w, in->s, &raw);
        else if (in->kind == WT_DICT)
            init_from(in->dict, &raw);
        if (!raw.v[C_BASE].p)
            raw.v[C_BASE] = base;
        ok = ok && build(w, x, &raw, false) && !js_has_exception(w->cx);
    }
    for (int i = 0; ok && i < NC; i++)
        if (x->c[i].groups) {
            web_type_error(w, "A route takes no pattern with regular expressions.");
            ok = false;
        }
    if (ok) {
        buf_printf(out, "[%d", x->c[C_PATHNAME].icase);
        for (int i = 0; i < NC; i++) {
            buf_putc(out, ',');
            json_quote(out, str_eq(x->c[i].pattern, S("*")) ? S("") : x->c[i].source);
        }
        buf_putc(out, ']');
    }
    pat_free(NULL, &made);
    return ok;
}

/**
 * Tell whether a URL matches a pattern that web_pattern_put wrote.
 * @param p (const Json*)
 * @param url (Str)
 * @param stop (bool (*)(void*)) asked while matching: true gives up
 * @param ud (void*)
 * @return (bool)
 */
bool web_pattern_fits(const Json* p, Str url, bool (*stop)(void*), void* ud) {
    Url u;
    if (!p->child || !url_parse(url, NULL, &u))
        return false;
    char port[16];
    Str parts[NC];
    url_parts(&u, port, parts);
    int flags     = RE_SETS | (p->child->number > 0 ? RE_ICASE : 0);
    const Json* c = p->child->next;
    bool ok       = true;
    for (int i = 0; ok && i < NC; i++, c = c ? c->next : NULL) {
        if (!c) {
            ok = false;
            break;
        }
        if (!c->text.n)
            continue;
        const char* err = NULL;
        u16* e          = xmalloc((utf8_to_utf16_len(c->text) + 1) * 2);
        u16* in         = xmalloc((utf8_to_utf16_len(parts[i]) + 1) * 2);
        Regexp* re =
            re_compile(e, utf8_to_utf16(c->text, e), i >= C_PATHNAME ? flags : RE_SETS, &err);
        i32* caps = re ? xmalloc(sizeof(i32) * 2 * (size_t)re_ngroups(re)) : NULL;
        ok        = re && re_exec(re, in, 2, utf8_to_utf16(parts[i], in), 0, caps, stop, ud) == 1;
        free(caps);
        re_free(re);
        free(e);
        free(in);
    }
    url_free(&u);
    return ok;
}
