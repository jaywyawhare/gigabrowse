#include "internal.h"
#include "net.h"

enum {
    URL_MOST    = 512 << 10,
    ORIGIN_MOST = 2048,
    TEXT_MOST   = 512 << 10,
    SIDE_MOST   = 16384,
    LAST_SLOT   = 3
};

static const IpcMessage messages[RM_COUNT] = {
    [RM_FETCH] =
        IPC_MESSAGE(RmFetch, IPC_CHILD, IPC_STR(RmFetch, url, URL_MOST),
                    IPC_STR(RmFetch, origin, ORIGIN_MOST), IPC_STR(RmFetch, method, 64),
                    IPC_BLOB(RmFetch, headers, 64 << 10), IPC_STR(RmFetch, dest, 32),
                    IPC_STR(RmFetch, integrity, 4096), IPC_NUM(RmFetch, mode, MODE_SAME_ORIGIN),
                    IPC_NUM(RmFetch, cred, CRED_INCLUDE), IPC_NUM(RmFetch, redirect, REDIR_MANUAL),
                    IPC_NUM(RmFetch, cache, CACHE_ONLY), IPC_BLOB(RmFetch, body, 256 << 10)),
    [RM_COOKIES_GET] = IPC_MESSAGE(RmUrl, IPC_CHILD, IPC_STR(RmUrl, url, URL_MOST)),
    [RM_COOKIES_SET] = IPC_MESSAGE(RmCookie, IPC_CHILD, IPC_STR(RmCookie, url, URL_MOST),
                                   IPC_BLOB(RmCookie, line, 8192)),
    [RM_STORE_GET]   = IPC_MESSAGE(RmStore, IPC_CHILD, IPC_STR(RmStore, origin, ORIGIN_MOST),
                                   IPC_BLOB(RmStore, key, 64 << 10), IPC_BLOB(RmStore, value, 0)),
    [RM_STORE_SET] =
        IPC_MESSAGE(RmStore, IPC_CHILD, IPC_STR(RmStore, origin, ORIGIN_MOST),
                    IPC_BLOB(RmStore, key, 64 << 10), IPC_BLOB(RmStore, value, TEXT_MOST)),
    [RM_NAVIGATE]     = IPC_MESSAGE(RmUrl, IPC_CHILD, IPC_STR(RmUrl, url, URL_MOST)),
    [RM_DOWNLOAD]     = IPC_MESSAGE(RmDownload, IPC_CHILD, IPC_STR(RmDownload, url, URL_MOST),
                                    IPC_STR(RmDownload, name, 255)),
    [RM_POST_MESSAGE] = IPC_MESSAGE(
        RmPostMessage, IPC_CHILD, IPC_NUM(RmPostMessage, to, UINT64_MAX),
        IPC_STR(RmPostMessage, origin, ORIGIN_MOST), IPC_STR(RmPostMessage, to_origin, ORIGIN_MOST),
        IPC_BLOB(RmPostMessage, data, TEXT_MOST)),
    [RM_CLIPBOARD_WRITE] = IPC_MESSAGE(RmText, IPC_CHILD, IPC_STR(RmText, text, TEXT_MOST)),

    [RM_FRAME] = IPC_MESSAGE(RmFrame, IPC_CHILD, IPC_NUM(RmFrame, slot, LAST_SLOT),
                             IPC_NUM(RmFrame, w, SIDE_MOST), IPC_NUM(RmFrame, h, SIDE_MOST),
                             IPC_NUM(RmFrame, x, SIDE_MOST), IPC_NUM(RmFrame, y, SIDE_MOST),
                             IPC_NUM(RmFrame, dw, SIDE_MOST), IPC_NUM(RmFrame, dh, SIDE_MOST)),
    [RM_TITLE] = IPC_MESSAGE(RmText, IPC_CHILD, IPC_STR(RmText, text, 4096)),
    [RM_ANSWER] =
        IPC_MESSAGE(RmAnswer, IPC_BROKER, IPC_NUM(RmAnswer, ok, 1), IPC_NUM(RmAnswer, status, 999),
                    IPC_BLOB(RmAnswer, data, TEXT_MOST), IPC_MEMORY(RmAnswer, large, 2ull << 30)),
};

const IpcProtocol renderer_protocol = {"renderer", messages, RM_COUNT};

/**
 * Write the site of an address or origin; false when it has none that anybody could share.
 * @param url (Str)
 * @param out (Buf*)
 * @return (bool)
 */
bool sandbox_site(Str url, Buf* out) {
    Url u;
    if (!url_parse(url, NULL, &u))
        return false;
    const bool file = str_eq(u.scheme, S("file"));
    const bool web  = u.host.n && (str_eq(u.scheme, S("http")) || str_eq(u.scheme, S("https")));
    if (file)
        buf_puts(out, S("file://"));
    else if (web)
        url_site(&u, out);
    url_free(&u);
    return file || web;
}

/**
 * Tell whether an address or origin belongs to the site of a renderer.
 * @param who (const SbIdentity*)
 * @param url (Str)
 * @return (bool)
 */
static bool owns(const SbIdentity* who, Str url) {
    Buf site      = {0};
    const bool ok = sandbox_site(url, &site) && str_eq(buf_str(&site), who->site);
    buf_free(&site);
    return ok;
}

/**
 * Tell whether a renderer may speak as an origin: one of its site, or "null", which owns nothing.
 * @param who (const SbIdentity*)
 * @param origin (Str)
 * @return (bool)
 */
static bool may_be(const SbIdentity* who, Str origin) {
    return str_eq(origin, S("null")) || owns(who, origin);
}

typedef enum Place {
    AT_WEB   = 1 << 0,
    AT_DATA  = 1 << 1,
    AT_BLOB  = 1 << 2,
    AT_FILE  = 1 << 3,
    AT_BLANK = 1 << 4,
    AT_MAIL  = 1 << 5
} Place;

/**
 * Tell whether an address, read the way the network reads it, is of one of some places.
 * @param who (const SbIdentity*)
 * @param url (Str)
 * @param places (u32)
 * @return (bool)
 */
static bool is_at(const SbIdentity* who, Str url, u32 places) {
    static const struct {
        const char* scheme;
        Place place;
    } rows[] = {{"http", AT_WEB},  {"https", AT_WEB},   {"data", AT_DATA},  {"blob", AT_BLOB},
                {"file", AT_FILE}, {"about", AT_BLANK}, {"mailto", AT_MAIL}};

    Url u;
    u32 at = 0;
    if (!url_parse(url, NULL, &u))
        return false;
    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        if (str_eq(u.scheme, str_c(rows[i].scheme)))
            at = rows[i].place;
    if ((at == AT_BLOB && !str_starts(u.path, S("null/")) && !owns(who, u.path)) ||
        (at == AT_FILE && !str_eq(who->site, S("file://"))) ||
        (at == AT_BLANK && !str_eq(u.path, S("blank"))))
        at = 0;
    url_free(&u);
    return (at & places) != 0;
}

/**
 * Tell whether request headers are lines that a page is able to set.
 * @param lines (Str)
 * @return (bool)
 */
static bool headers_fine(Str lines) {
    while (lines.n) {
        const ptrdiff_t end = str_find_ch(lines, '\n');
        const Str line      = str_sub(lines, 0, end < 0 ? 0 : (size_t)end);
        const ptrdiff_t at  = str_find_ch(line, ':');
        if (at < 0)
            return false;
        const Str name = str_sub(line, 0, (size_t)at);
        const Str text = http_trim(str_sub(line, (size_t)at + 1, line.n));
        if (!header_name_ok(name) || !header_value_ok(text) || header_forbidden(name, text))
            return false;
        lines = str_sub(lines, (size_t)end + 1, lines.n);
    }
    return true;
}

/**
 * Check a request for a resource.
 * @param who (const SbIdentity*)
 * @param f (const RmFetch*)
 * @return (SbVerdict)
 */
static SbVerdict check_fetch(const SbIdentity* who, const RmFetch* f) {
    static const char* const dests[] = {
        "",         "audio",        "audioworklet", "font",   "image",         "json",
        "manifest", "paintworklet", "report",       "script", "serviceworker", "sharedworker",
        "style",    "text",         "track",        "video",  "webidentity",   "worker",
        "xslt"};
    bool known = false;
    for (size_t i = 0; i < ARRAY_LEN(dests); i++)
        known |= str_eq(f->dest, str_c(dests[i]));
    if (!known || !may_be(who, f->origin) || f->mode == MODE_NAVIGATE ||
        !header_name_ok(f->method) || method_forbidden(f->method) || !headers_fine(f->headers))
        return SB_END;
    return is_at(who, f->url, AT_WEB | AT_DATA | AT_BLOB | AT_FILE) ? SB_ALLOW : SB_REFUSE;
}

/**
 * Tell whether a name for a download is one of a file in the folder it goes to, on every system.
 * @param name (Str)
 * @return (bool)
 */
static bool plain_name(Str name) {
    for (size_t i = 0; i < name.n; i++)
        if ((u8)name.p[i] < ' ' || strchr("/\\:", name.p[i]))
            return false;
    return !name.n || name.p[0] != '.';
}

/**
 * Check that what changed lies inside the picture.
 * @param f (const RmFrame*)
 * @return (SbVerdict)
 */
static SbVerdict check_frame(const RmFrame* f) {
    return f->w && f->h && f->x + f->dw <= f->w && f->y + f->dh <= f->h ? SB_ALLOW : SB_END;
}

/**
 * Decide about a message of a renderer.
 * @param who (const SbIdentity*)
 * @param asked (const IpcIncoming*)
 * @return (SbVerdict)
 */
SbVerdict broker_check(const SbIdentity* who, const IpcIncoming* asked) {
    const void* m = asked->body;
    switch ((RendererMessage)asked->id) {
    case RM_FETCH:
        return check_fetch(who, m);
    case RM_COOKIES_GET:
        return owns(who, ((const RmUrl*)m)->url) ? SB_ALLOW : SB_END;
    case RM_COOKIES_SET:
        return owns(who, ((const RmCookie*)m)->url) ? SB_ALLOW : SB_END;
    case RM_STORE_GET:
    case RM_STORE_SET:
        return owns(who, ((const RmStore*)m)->origin) ? SB_ALLOW : SB_END;
    case RM_NAVIGATE:

        return is_at(who, ((const RmUrl*)m)->url, AT_WEB | AT_FILE | AT_BLOB | AT_BLANK | AT_MAIL)
                   ? SB_ALLOW
                   : SB_REFUSE;
    case RM_DOWNLOAD:
        return who->user_acted &&
                       is_at(who, ((const RmDownload*)m)->url, AT_WEB | AT_BLOB | AT_DATA) &&
                       plain_name(((const RmDownload*)m)->name)
                   ? SB_ALLOW
                   : SB_REFUSE;
    case RM_POST_MESSAGE:
        return may_be(who, ((const RmPostMessage*)m)->origin) ? SB_ALLOW : SB_END;
    case RM_CLIPBOARD_WRITE:
        return who->user_acted ? SB_ALLOW : SB_REFUSE;
    case RM_FRAME:
        return check_frame(m);
    case RM_TITLE:
        return SB_ALLOW;
    case RM_ANSWER:
    case RM_COUNT:
        break;
    }
    return SB_END;
}

/**
 * Tell whether bytes begin like a document or like data meant for a program: markup, JSON, or the
 * lines that keep JSON from being run as a script.
 * @param s (Str)
 * @return (bool)
 */
static bool looks_private(Str s) {
    if (str_starts(s, S("\xEF\xBB\xBF")))
        s = str_sub(s, 3, s.n);
    s = str_trim(s);
    if (!s.n || s.p[0] == '<' || str_starts(s, S("%PDF")) || str_starts(s, S(")]}")) ||
        str_starts(s, S("for(;;)")) || str_starts(s, S("for (;;)")) || str_starts(s, S("while(1)")))
        return true;
    if (s.p[0] == '[')
        return true;
    if (s.p[0] != '{')
        return false;
    s = str_trim(str_sub(s, 1, s.n));
    return !s.n || s.p[0] == '"' || s.p[0] == '}';
}

/**
 * Decide whether a response of another site may enter a renderer that asked for it without CORS.
 * @param who (const SbIdentity*)
 * @param r (const NetResponse*)
 * @param first_bytes (Str)
 * @return (bool)
 */
bool broker_response_allowed(const SbIdentity* who, const NetResponse* r, Str first_bytes) {
    static const char* const kinds[] = {
        "image/", "audio/", "video/", "font/", "application/font-", "application/x-font-"};
    static const char* const exact[] = {"text/css",
                                        "application/ogg",
                                        "application/wasm",
                                        "application/vnd.apple.mpegurl",
                                        "application/dash+xml",
                                        "text/vtt"};
    static const char* const never[] = {"application/gzip",
                                        "application/msword",
                                        "application/pdf",
                                        "application/vnd.ms-excel",
                                        "application/vnd.ms-powerpoint",
                                        "application/vnd.ms-word",
                                        "application/vnd.oasis.opendocument",
                                        "application/vnd.openxmlformats-officedocument",
                                        "application/x-protobuf",
                                        "application/zip",
                                        "multipart/",
                                        "text/csv",
                                        "text/event-stream"};
    if (r->type != RESP_OPAQUE || owns(who, r->raw_url.href))
        return true;
    MimeType m;
    bool fine = false, barred = false;
    bool stated = headers_extract_mime(&r->raw_headers, &m);
    if (stated) {
        fine = mime_is_javascript(m.essence);
        for (size_t i = 0; i < ARRAY_LEN(kinds); i++)
            fine |= str_starts(m.essence, str_c(kinds[i])) && !mime_is_xml(m.essence);
        for (size_t i = 0; i < ARRAY_LEN(exact); i++)
            fine |= str_eq(m.essence, str_c(exact[i]));
        fine |= str_eq(m.essence, S("image/svg+xml"));
        for (size_t i = 0; i < ARRAY_LEN(never); i++)
            barred |= str_starts(m.essence, str_c(never[i]));
        mime_free(&m);
    }
    return fine || (!barred && !(stated && headers_nosniff(&r->raw_headers)) &&
                    !looks_private(first_bytes));
}
