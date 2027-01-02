#include "translate.h"
#include "json.h"
#include "net.h"

const char* translate_default            = "https://api.mymemory.translated.net/get";
const char* const translate_company      = "MyMemory";
const char* const translate_company_host = "MyMemory (api.mymemory.translated.net)";

/**
 * Tell whether an address can be that of a server of one's own: https, or plain http on this
 * computer, without a password, question or mark.
 * @param url (Str)
 * @return (bool)
 */
bool translate_url_ok(Str url) {
    Url u   = {0};
    bool ok = url.n < 200 && url_parse(url, NULL, &u);
    ok      = ok && u.has_host && !u.username.n && !u.password.n && !u.has_query && !u.has_fragment;
    ok      = ok && (str_eq(u.scheme, S("https")) ||
                     (str_eq(u.scheme, S("http")) && host_near(u.host) == NEAR_COMPUTER));
    url_free(&u);
    return ok;
}

/**
 * Write how LibreTranslate names a language.
 * @param tag (Str)
 * @return (Str)
 */
static Str libre_name(Str tag) {
    if (str_ieq(tag, S("zh-TW")) || str_ieq(tag, S("zh-Hant")))
        return S("zt");
    const ptrdiff_t dash = str_find(tag, S("-"));
    return dash < 0 ? tag : str_sub(tag, 0, (size_t)dash);
}

/**
 * Write the request that translates one text: a GET of MyMemory, or a POST to a server of one's
 * own.
 * @param service (Str) empty: MyMemory
 * @param text (Str)
 * @param from (Str) empty: to be found out
 * @param to (Str)
 * @param url (Buf*)
 * @param body (Buf*) stays empty for a GET
 * @return (void)
 */
void translate_request(Str service, Str text, Str from, Str to, Buf* url, Buf* body) {
    if (!service.n) {
        Buf pair = {0}, query = {0};
        buf_printf(&pair, STR_FMT "|" STR_FMT, STR_ARG(from.n ? from : S("Autodetect")),
                   STR_ARG(to));
        url_form_append(&query, S("q"), text);
        url_form_append(&query, S("langpair"), buf_str(&pair));
        buf_printf(url, "%s?" STR_FMT, translate_default, STR_ARG(buf_str(&query)));
        buf_free(&pair);
        buf_free(&query);
        return;
    }
    while (service.n && service.p[service.n - 1] == '/')
        service.n--;
    buf_puts(url, service);
    buf_puts(url, S("/translate"));
    buf_puts(body, S("{\"q\":"));
    json_quote(body, text);
    buf_puts(body, S(",\"source\":"));
    json_quote(body, from.n ? libre_name(from) : S("auto"));
    buf_puts(body, S(",\"target\":"));
    json_quote(body, libre_name(to));
    buf_puts(body, S(",\"format\":\"text\"}"));
}

/**
 * Return the status that MyMemory puts into its answer, as a number or as a string.
 * @param j (const Json*)
 * @return (int)
 */
static int said_status(const Json* j) {
    const Json* s = json_get(j, "responseStatus");
    i64 n         = 0;
    if (s && s->type == JSON_NUMBER)
        return (int)s->number;
    for (size_t i = 0; s && i < s->text.n && s->text.p[i] >= '0' && s->text.p[i] <= '9'; i++)
        n = MIN(n * 10 + s->text.p[i] - '0', 999);
    return (int)n;
}

/**
 * Read an answer. MyMemory reports errors and its daily limit with HTTP 200.
 * @param service (Str) empty: MyMemory
 * @param status (int) of HTTP
 * @param body (Str)
 * @param out (Buf*) the translation, for TR_OK
 * @return (TrGot)
 */
TrGot translate_answer(Str service, int status, Str body, Buf* out) {
    Arena a       = {0};
    const Json* j = json_parse_most(&a, body, 4000);
    TrGot got     = status == 429 ? TR_LIMIT : TR_FAILED;
    Str text      = {0};
    if (got != TR_LIMIT && status == 200 && j) {
        const Json* data = service.n ? j : json_get(j, "responseData");
        text             = data ? json_text(data, "translatedText") : S("");
        const int said   = service.n ? 200 : said_status(j);
        if (!service.n && (said == 429 || json_true(j, "quotaFinished") ||
                           str_starts(text, S("MYMEMORY WARNING"))))
            got = TR_LIMIT;
        else if (!service.n && str_find(text, S("TWO DISTINCT LANGUAGES")) >= 0)
            got = TR_SAME;
        else if (said == 200 && text.n && text.n <= 4 * TR_TEXT_MOST)
            got = TR_OK;
    }
    if (got == TR_OK)
        buf_puts(out, text);
    arena_free(&a);
    return got;
}

/**
 * Tell how much of a text goes into one request: up to the end of a sentence, else of a word, else
 * of a character.
 * @param text (Str)
 * @param most (size_t) at least 4
 * @return (size_t)
 */
size_t translate_cut(Str text, size_t most) {
    if (text.n <= most)
        return text.n;
    size_t word = 0;
    for (size_t i = most; i > 1; i--) {
        if (text.p[i] != ' ')
            continue;
        if (text.p[i - 1] == '.' || text.p[i - 1] == '!' || text.p[i - 1] == '?')
            return i;
        word = word ? word : i;
    }
    if (word)
        return word;
    while (most > 1 && ((u8)text.p[most] & 0xC0) == 0x80)
        most--;
    return most;
}
