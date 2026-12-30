#pragma once
#include "http_server.h"
#include <openssl/ech.h>

/**
 * Make keys for hiding names, and what the DNS says of them.
 * @param list (Buf*) gets the ECHConfigList
 * @return (OSSL_ECHSTORE*)
 */
static OSSL_ECHSTORE* make_keys(Buf* list) {
    OSSL_ECHSTORE *made = OSSL_ECHSTORE_new(NULL, NULL), *es = OSSL_ECHSTORE_new(NULL, NULL);
    OSSL_HPKE_SUITE suite = OSSL_HPKE_SUITE_DEFAULT;
    BIO* pem              = BIO_new(BIO_s_mem());
    char* text            = NULL;
    CHECK(OSSL_ECHSTORE_new_config(made, OSSL_ECH_CURRENT_VERSION, 0, "cover.test", suite) == 1);
    CHECK(OSSL_ECHSTORE_write_pem(made, 0, pem) == 1);
    long n      = BIO_get_mem_data(pem, &text);
    Str all     = str_n(text, (size_t)n);
    Str begin   = S("-----BEGIN ECHCONFIG-----\n");
    ptrdiff_t a = str_find(all, begin), z = str_find(all, S("\n-----END ECHCONFIG"));
    CHECK(a >= 0 && z > a &&
          base64_decode_forgiving(str_sub(all, (size_t)a + begin.n, (size_t)z), list));
    CHECK(OSSL_ECHSTORE_read_pem(es, pem, OSSL_ECH_FOR_RETRY) == 1);
    BIO_free(pem);
    OSSL_ECHSTORE_free(made);
    return es;
}
