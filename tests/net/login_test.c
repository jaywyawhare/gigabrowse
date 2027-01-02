#include "../../src/net/login.h"
#include "../test.h"

/**
 * Read the first challenge of a header as Digest.
 * @param header (const char*)
 * @param out (DigestAsk*)
 * @return (bool)
 */
static bool read_digest(const char* header, DigestAsk* out) {
    Str v = str_c(header);
    Challenge c;
    return login_challenge(&v, &c) && digest_read(&c, out);
}

/**
 * Check the examples of RFC 7616, 3.9.1.
 * @return (void)
 */
static void test_digest(void) {
    static const struct {
        const char *alg, *response;
    } all[] = {{"MD5", "response=\"8ca523f5e9506fed4657c9700eebdbec\""},
               {"SHA-256", "response=\"753927fa0e85d155564e2e272a28d1802ca10daf449"
                           "6794697cf8db5856cb6c1\""}};

    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        char header[600];
        DigestAsk d;
        Buf out = {0};
        snprintf(header, sizeof header,
                 "Digest realm=\"http-auth@example.org\", qop=\"auth, auth-int\", algorithm=%s, "
                 "nonce=\"7ypf/xlj9XXwfDPEoM4URrv/xwf94BcCAzFZH4GiTo0v\", "
                 "opaque=\"FQhe/qaU925kfnzjCev0ciny7QMkPqMAFRtzCUYo5tdS\"",
                 all[i].alg);
        CHECK(read_digest(header, &d));
        digest_put(&d,
                   &(DigestUse){S("GET"), S("/dir/index.html"), S("Mufasa"), S("Circle of Life"),
                                "f2/wE4q74E6zIJEtWaHKaf5wv/H5QzzpXusqGemxURZJ", 1},
                   &out);
        buf_putc(&out, 0);
        CHECK(strstr(out.p, all[i].response));
        CHECK(strstr(out.p, "qop=auth, nc=00000001"));
        CHECK(strstr(out.p, "opaque=\"FQhe/qaU925kfnzjCev0ciny7QMkPqMAFRtzCUYo5tdS\""));
        buf_free(&out);
    }
    DigestAsk d;
    CHECK(!read_digest("Digest realm=\"basic\"", &d));
    CHECK(!read_digest("Digest realm=\"a\", nonce=\"n\", qop=\"auth-int\"", &d));
    CHECK(!read_digest("Digest realm=\"a\", nonce=\"n\", algorithm=token", &d));
    CHECK(read_digest("digest nonce=n, realm=\"a \\\"b\\\"\", stale=TRUE", &d));
    CHECK(d.stale && !d.qop && !strcmp(d.realm, "a \"b\""));
}

/**
 * Check that the challenges of one header are told apart.
 * @return (void)
 */
static void test_challenges(void) {
    Str v = S("Negotiate, NTLM TlRMTVNTUAAC==, Basic realm=\"x, NTLM\", Digest nonce=\"n\"");
    Challenge c;
    CHECK(login_challenge(&v, &c) && str_eq(c.scheme, S("Negotiate")) && !c.token.n);
    CHECK(login_challenge(&v, &c) && str_eq(c.scheme, S("NTLM")));
    CHECK(str_eq(c.token, S("TlRMTVNTUAAC==")));
    CHECK(login_challenge(&v, &c) && str_eq(c.scheme, S("Basic")));
    CHECK(str_eq(c.params, S("realm=\"x, NTLM\"")));
    CHECK(login_challenge(&v, &c) && str_eq(c.scheme, S("Digest")));
    CHECK(!login_challenge(&v, &c));
}

/**
 * Check the NTLM version 2 example of MS-NLMP, 4.2.4.
 * @return (void)
 */
static void test_ntlm(void) {
    static const char type2[] = "NTLMSSP\0\2\0\0\0"
                                "\x0c\0\x0c\0\x38\0\0\0"
                                "\x33\x82\x8a\xe2"
                                "\x01\x23\x45\x67\x89\xab\xcd\xef"
                                "\0\0\0\0\0\0\0\0"
                                "\x24\0\x24\0\x44\0\0\0"
                                "\x06\0\x70\x17\0\0\0\x0f"
                                "S\0e\0r\0v\0e\0r\0"
                                "\x02\0\x0c\0D\0o\0m\0a\0i\0n\0"
                                "\x01\0\x0c\0S\0e\0r\0v\0e\0r\0"
                                "\0\0\0\0";
    static const u8 proof[]   = {0x68, 0xcd, 0x0a, 0xb8, 0x51, 0xe5, 0x1c, 0x96,
                                 0xaa, 0xbc, 0x92, 0x7b, 0xeb, 0xef, 0x6a, 0x1c};
    static const u8 lm[]      = {0x86, 0xc3, 0x50, 0x97, 0xac, 0x9c, 0xec, 0x10,
                                 0x25, 0x54, 0x76, 0x4a, 0x57, 0xcc, 0xcc, 0x19};
    NtlmUse use               = {.user = S("Domain\\User"), .password = S("Password")};
    memset(use.challenge, 0xaa, sizeof use.challenge);
    Buf out = {0};
    CHECK(ntlm_type3(str_n(type2, sizeof type2 - 1), &use, &out));
    CHECK(out.n > 64 && !memcmp(out.p, "NTLMSSP\0\3\0\0\0", 12));
    const u8* p = (const u8*)out.p;
    CHECK(!memcmp(p + (p[16] | p[17] << 8), lm, sizeof lm));
    CHECK(!memcmp(p + (p[24] | p[25] << 8), proof, sizeof proof));
    out.n = 0;
    CHECK(!ntlm_type3(str_n(type2, 40), &use, &out));
    CHECK(!ntlm_type3(str_n(type2, 60), &use, &out));
    buf_free(&out);
}

/**
 * Run them.
 * @return (int)
 */
int main(void) {
    test_digest();
    test_challenges();
    test_ntlm();
    TEST_DONE();
}
