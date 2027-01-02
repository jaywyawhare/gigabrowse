#include "make_pdf.h"
#include "image.h"
#include <math.h>
#include <openssl/evp.h>

/**
 * Returns the text of a page; the caller frees it.
 * @param d (PdfFile*)
 * @param page (int)
 * @return (Buf)
 */
static Buf text_of(PdfFile* d, int page) {
    PdfText* t = pdf_text(d, page);
    Buf b      = {0};
    buf_puts(&b, buf_str(&t->text));
    CHECK(t->n == 0 || t->c[t->n - 1].off < t->text.n);
    pdf_text_free(t);
    return b;
}

/**
 * Checks that a file opens and that its first page has a text.
 * @param m (Maker*)
 * @param want (const char*)
 * @return (void)
 */
static void check_text(Maker* m, const char* want) {
    PdfStatus st;
    PdfFile* d = open_made(m, &st);
    CHECK(d && st == PDF_OK);
    if (!d)
        return;
    Buf b = text_of(d, 0);
    CHECK_STR(str_trim(buf_str(&b)), str_c(want));
    buf_free(&b);
    pdf_close(d);
}

static const char hello[] = "BT /F1 20 Tf 10 50 Td (Hello PDF) Tj ET";

/**
 * Size, title, text with its places.
 * @return (void)
 */
static void test_basics(void) {
    Maker m = {0};
    put_page(&m, "/Rotate 90", hello);
    put_obj(&m, 8, "<</Title<FEFF005400E4>>>");
    put_end(&m, "/Info 8 0 R");
    PdfStatus st;
    PdfFile* d = open_made(&m, &st);
    CHECK(d && st == PDF_OK && pdf_page_count(d) == 1);
    f32 w, h;
    CHECK_STR(pdf_title(d), S("T\xC3\xA4"));
    pdf_page_size(d, 0, &w, &h);
    CHECK(w == 100 && h == 200);
    PdfText* t = pdf_text(d, 0);
    CHECK_STR(str_trim(buf_str(&t->text)), S("Hello PDF"));
    CHECK(t->n >= 9 && t->c[1].r.y > t->c[0].r.y);
    pdf_text_free(t);
    CHECK(!pdf_changed(d));
    pdf_close(d);

    put_page(&m, "", "BT /F1 12 Tf 10 80 Td (one) Tj 0 -20 Td (two) Tj 60 0 Td (three) Tj ET");
    check_text(&m, "one\ntwo three");
}

/**
 * Files whose structure is damaged.
 * @return (void)
 */
static void test_repair(void) {
    Maker m = {0};
    put_page(&m, "", hello);
    put_end(&m, "");
    for (size_t i = 0; i < m.b.n; i++)
        if (!strncmp(m.b.p + i, " 00000 n", 8))
            m.b.p[i - 2] = '9';
    check_text(&m, "Hello PDF");

    put_page(&m, "", hello);
    check_text(&m, "Hello PDF");

    buf_puts(&m.b, S("HTTP/1.1 200 OK\r\n\r\n"));
    size_t junk = m.b.n;
    buf_puts(&m.b, S("%PDF-1.4\n"));
    put_page(&m, "", hello);
    for (int i = 0; i < 64; i++)
        m.at[i] -= m.at[i] ? junk : 0;
    put_end(&m, "");
    check_text(&m, "Hello PDF");

    put_page(&m, "", hello);
    put_end(&m, "");
    for (size_t i = 0; i + 8 < m.b.n; i++)
        if (!strncmp(m.b.p + i, "/Length 3", 9))
            m.b.p[i + 8] = '9';
    check_text(&m, "Hello PDF");

    PdfStatus st;
    Buf no = {0};
    buf_puts(&no, S("%PDF-1.4\nnothing here"));
    CHECK(!pdf_open(&no, &st) && st == PDF_DAMAGED);
    no = (Buf){0};
    CHECK(!pdf_open(&no, &st) && st == PDF_DAMAGED);
}

/**
 * Appends a big-endian number.
 * @param b (Buf*)
 * @param v (u32)
 * @param n (int)
 * @return (void)
 */
static void be(Buf* b, u32 v, int n) {
    while (n--)
        buf_putc(b, (char)(v >> 8 * n));
}

/**
 * Objects in an object stream, found by a cross-reference stream with a predictor.
 * @return (void)
 */
static void test_xref_stream(void) {
    Maker m                   = {0};
    static const char one[]   = "<</Type/Catalog/Pages 2 0 R>>",
                      two[]   = "<</Type/Pages/Kids[3 0 R]/Count 1>>",
                      three[] = "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R"
                                "/Resources<</Font<</F1 5 0 R>>>>>>",
                      five[]  = "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>";
    Buf in = {0}, z = {0};
    buf_printf(&in, "1 0 2 %zu 3 %zu 5 %zu ", sizeof one, sizeof one + sizeof two,
               sizeof one + sizeof two + sizeof three);
    size_t first = in.n;
    buf_printf(&in, "%s %s %s %s", one, two, three, five);
    deflate_zlib(buf_str(&in), &z);
    char dict[128];
    snprintf(dict, sizeof dict, "/Type/ObjStm/N 4/First %zu/Filter/FlateDecode", first);
    put_stream(&m, 4, "", str_c(hello));
    put_stream(&m, 6, dict, buf_str(&z));
    Buf rows = {0}, up = {0};
    size_t at = m.b.n;
    for (u32 i = 0; i < 8; i++) {
        bool packed = i == 1 || i == 2 || i == 3 || i == 5;
        be(&rows, i == 0 ? 0 : packed ? 2 : 1, 1);
        be(&rows, packed ? 6 : i == 7 ? (u32)at : (u32)m.at[i], 3);
        be(&rows, packed ? (i == 5 ? 3 : i - 1) : 0, 1);
    }
    for (size_t i = 0; i < rows.n; i++) {
        if (i % 5 == 0)
            buf_putc(&up, 2);
        buf_putc(&up, (char)(rows.p[i] - (i >= 5 ? rows.p[i - 5] : 0)));
    }
    z.n = 0;
    deflate_zlib(buf_str(&up), &z);
    put_stream(&m, 7,
               "/Type/XRef/Size 8/Root 1 0 R/W[1 3 1]/Filter/FlateDecode"
               "/DecodeParms<</Predictor 12/Columns 5>>",
               buf_str(&z));
    buf_printf(&m.b, "startxref\n%zu\n%%%%EOF", at);
    check_text(&m, "Hello PDF");
    buf_free(&in);
    buf_free(&z);
    buf_free(&rows);
    buf_free(&up);
}

/**
 * Checks the text of a page whose content went through a filter.
 * @param dict (const char*)
 * @param data (Str)
 * @return (void)
 */
static void check_filter(const char* dict, Str data) {
    Maker m = {0};
    put_page(&m, "", "");
    m.b.n   = m.at[4];
    m.at[6] = 0;
    put_stream(&m, 4, dict, data);
    put_obj(&m, 5, "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>");
    put_end(&m, "");
    check_text(&m, "Hello PDF");
}

/**
 * The filters for text, and pictures in each of the others.
 * @return (void)
 */
static void test_filters(void) {
    Buf z = {0}, x = {0};
    deflate_zlib(str_c(hello), &z);
    check_filter("/Filter/FlateDecode", buf_str(&z));
    check_filter("/Filter[/FlateDecode]", str_sub(buf_str(&z), 0, z.n - 3));
    for (size_t i = 0; i < z.n; i++)
        buf_printf(&x, "%02X", (u8)z.p[i]);
    buf_putc(&x, '>');
    check_filter("/Filter[/ASCIIHexDecode/FlateDecode]", buf_str(&x));
    x.n = 0;
    buf_putc(&x, (char)(sizeof hello - 2));
    buf_puts(&x, str_c(hello));
    buf_putc(&x, (char)128);
    check_filter("/Filter/RunLengthDecode", buf_str(&x));
    x.n = 0;
    for (size_t i = 0; i < sizeof hello - 1; i += 4) {
        u32 v = 0;
        int n = (int)MIN(sizeof hello - 1 - i, 4);
        for (int k = 0; k < 4; k++)
            v = v << 8 | (k < n ? (u8)hello[i + (size_t)k] : 0u);
        char c[5];
        for (int k = 4; k >= 0; k--, v /= 85)
            c[k] = (char)('!' + v % 85);
        buf_put(&x, c, (size_t)n + 1);
    }
    buf_puts(&x, S("~>"));
    check_filter("/Filter/ASCII85Decode", buf_str(&x));
    x.n      = 0;
    u64 hold = 256;
    int bits = 9;
    for (size_t i = 0; i <= sizeof hello - 1; i++) {
        hold = hold << 9 | (i < sizeof hello - 1 ? (u8)hello[i] : 257u);
        for (bits += 9; bits >= 8; bits -= 8)
            buf_putc(&x, (char)(hold >> (bits - 8)));
    }
    buf_putc(&x, (char)(hold << (8 - bits)));
    check_filter("/Filter/LZWDecode", buf_str(&x));
    buf_free(&z);
    buf_free(&x);
}

/**
 * Draws a picture of 16 by 16 pixels over the left half of the page.
 * @param dict (const char*)
 * @param data (Str)
 * @return (Surface*)
 */
static Surface* draw_picture(const char* dict, Str data) {
    Maker m = {0};
    put_page(&m, "", "q 100 0 0 100 0 0 cm /X1 Do Q");
    char all[512];
    snprintf(all, sizeof all, "/Subtype/Image/Width 16/Height 16%s", dict);
    put_stream(&m, 7, all, data);
    put_end(&m, "");
    PdfStatus st;
    PdfFile* d = open_made(&m, &st);
    CHECK(d);
    Surface* s = draw_page(d, 0, 1);
    pdf_close(d);
    return s;
}

/**
 * Pictures: raw, indexed, masked by colour, fax, JBIG2, JPEG 2000, and a mask of their own.
 * @return (void)
 */
static void test_pictures(void) {
    Buf b = {0};
    for (int i = 0; i < 256; i++) {
        bool a = i % 16 < 8 && i < 128, c = i % 16 >= 8 && i >= 128;
        be(&b, a ? 0xff0000 : c ? 0x0000ff : 0xffffff, 3);
    }
    Surface* s = draw_picture("/BitsPerComponent 8/ColorSpace/DeviceRGB", buf_str(&b));
    CHECK(pixel(s, 20, 20) == 0xff0000 && pixel(s, 80, 80) == 0x0000ff &&
          pixel(s, 80, 20) == 0xffffff);
    surface_free(s);
    s = draw_picture("/BitsPerComponent 8/ColorSpace/DeviceRGB/Mask[255 255 0 0 0 0]", buf_str(&b));
    CHECK(pixel(s, 20, 20) == 0xffffff && pixel(s, 80, 80) == 0x0000ff);
    surface_free(s);
    s = draw_picture("/ColorSpace/DeviceRGB/BitsPerComponent 8/Filter/JPXDecode",
                     str_n((const char*)jpx_sample, sizeof jpx_sample));
    CHECK(near(pixel(s, 20, 20), 0xff0000, 24) && near(pixel(s, 80, 80), 0x0000ff, 24) &&
          near(pixel(s, 80, 20), 0xffffff, 24));
    surface_free(s);
    b.n = 0;
    for (int i = 0; i < 32; i++)
        be(&b, i % 2 ? 0xafff : 0x0055, 2);
    s = draw_picture(
        "/BitsPerComponent 2/ColorSpace[/Indexed/DeviceRGB 3<ff000000ff000000ff123456>]",
        buf_str(&b));
    CHECK(pixel(s, 12, 50) == 0xff0000 && pixel(s, 37, 50) == 0x00ff00);
    surface_free(s);
    static const u8 g4[] = {0x33, 0x17, 0xFF, 0xFF, 0xFF, 0xF0, 0x01, 0x00, 0x10};
    s = draw_picture("/BitsPerComponent 1/ColorSpace/DeviceGray/Filter/CCITTFaxDecode"
                     "/DecodeParms<</K -1/Columns 16/Rows 16>>",
                     str_n((const char*)g4, sizeof g4));
    CHECK(pixel(s, 20, 8) == 0xffffff && pixel(s, 80, 8) == 0 && pixel(s, 20, 90) == 0xffffff &&
          pixel(s, 80, 90) == 0);
    surface_free(s);
    b.n = 0;
    be(&b, 0, 4);
    be(&b, 48, 1);
    be(&b, 1, 2);
    be(&b, 19, 4);
    be(&b, 16, 4);
    be(&b, 16, 4);
    be(&b, 0, 4);
    be(&b, 0, 4);
    be(&b, 0, 3);
    be(&b, 1, 4);
    be(&b, 38, 1);
    be(&b, 1, 2);
    be(&b, 18 + sizeof g4, 4);
    be(&b, 16, 4);
    be(&b, 16, 4);
    be(&b, 0, 4);
    be(&b, 0, 4);
    be(&b, 0, 1);
    be(&b, 1, 1);
    buf_put(&b, g4, sizeof g4);
    s = draw_picture("/BitsPerComponent 1/ColorSpace/DeviceGray/Filter/JBIG2Decode", buf_str(&b));
    CHECK(pixel(s, 20, 8) == 0xffffff && pixel(s, 80, 8) == 0 && pixel(s, 80, 90) == 0);
    surface_free(s);
    buf_free(&b);
}

/**
 * JPEG 2000 pictures with a palette of 118 bits and with a tile of 180 levels.
 * @return (void)
 */
static void test_odd_jpx(void) {
    Buf b = {0};
    be(&b, 8 + 8 + 4 + 15, 4);
    be(&b, 0x6A703268, 4);
    be(&b, 8 + 4 + 15, 4);
    be(&b, 0x70636C72, 4);
    be(&b, 1, 2);
    be(&b, 1, 1);
    be(&b, 117, 1);
    for (int i = 0; i < 15; i++)
        be(&b, 255, 1);
    be(&b, 0, 4);
    be(&b, 0x6A703263, 4);
    buf_put(&b, jpx_sample, sizeof jpx_sample);
    Surface* s =
        draw_picture("/ColorSpace/DeviceRGB/BitsPerComponent 8/Filter/JPXDecode", buf_str(&b));
    CHECK(near(pixel(s, 20, 20), 0xff0000, 24) && near(pixel(s, 80, 80), 0x0000ff, 24));
    surface_free(s);
    b.n         = 0;
    size_t head = 0;
    while (jpx_sample[head] != 0xFF || jpx_sample[head + 1] != 0x90)
        head++;
    buf_put(&b, jpx_sample, head);
    be(&b, 0xFF90000A, 4);
    be(&b, 0, 4);
    be(&b, 1, 4);
    be(&b, 0xFF52000C, 4);
    be(&b, 1, 4);
    be(&b, 0x01B40404, 4);
    be(&b, 1, 2);
    be(&b, 0xFF930000, 4);
    surface_free(
        draw_picture("/ColorSpace/DeviceRGB/BitsPerComponent 8/Filter/JPXDecode", buf_str(&b)));
    buf_free(&b);
}

/**
 * JBIG2 pictures that ask for a line of two thousand million pixels, and for a symbol that lies as
 * far away as numbers go.
 * @return (void)
 */
static void test_odd_jbig2(void) {
    static const u8 wide[] = {
        0x00, 0x00, 0x00, 0x7d, 0x00, 0x00, 0x1b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xa7, 0xa7, 0xa7, 0xa7, 0xa7, 0x87, 0xa7, 0xa7, 0xa7, 0xa7, 0xa7, 0xa7, 0xa7, 0xa7,
        0x0d, 0x2b, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xdd, 0xc3,
        0x1b, 0x37, 0x7d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0xee, 0xed, 0x87, 0xfb, 0xcb, 0x2b, 0xff, 0xac};
    static const u8 far[] = {0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2d,
                             0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x76, 0x76, 0x76, 0x76, 0x76,
                             0x76, 0x01, 0x00, 0x00, 0x00, 0x31, 0x00, 0x00, 0x00, 0x38, 0x0a, 0x63,
                             0x00, 0x00, 0xff, 0x06, 0x40, 0x00, 0x00, 0x00, 0x2d, 0x01, 0x00, 0x00,
                             0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x07, 0x08, 0x70, 0x41, 0xd0};
    const Str all[] = {str_n((const char*)wide, sizeof wide), str_n((const char*)far, sizeof far)};
    for (size_t i = 0; i < ARRAY_LEN(all); i++) {
        f64 t0 = cpu_ms();
        surface_free(
            draw_picture("/BitsPerComponent 1/ColorSpace/DeviceGray/Filter/JBIG2Decode", all[i]));
        CHECK(cpu_ms() - t0 < 5000);
    }
}

/**
 * Pictures that say they are far larger than their data end soon and need no memory for all of it.
 * @return (void)
 */
static void test_huge_pictures(void) {
    static const char* const sizes[] = {"/Width 2147483647/Height 1", "/Width 1/Height 2147483647",
                                        "/Width 1048576/Height 1048576",
                                        "/Width 65000/Height 65000"};
    static const char* const kinds[] = {"/ImageMask true/BitsPerComponent 1",
                                        "/BitsPerComponent 8/ColorSpace/DeviceRGB",
                                        "/Decode[0 1]/BitsPerComponent 16/ColorSpace/DeviceGray"};
    for (size_t i = 0; i < ARRAY_LEN(sizes) * ARRAY_LEN(kinds); i++) {
        Maker m = {0};
        char dict[256];
        put_page(&m, "", "q 100 0 0 100 0 0 cm /X1 Do Q 1 0 0 rg 0 0 100 50 re f");
        snprintf(dict, sizeof dict, "/Subtype/Image%s%s", sizes[i % ARRAY_LEN(sizes)],
                 kinds[i / ARRAY_LEN(sizes)]);
        put_stream(&m, 7, dict, S("abcdefgh"));
        put_end(&m, "");
        PdfStatus st;
        PdfFile* d = open_made(&m, &st);
        f64 t0     = cpu_ms();
        Surface* s = draw_page(d, 0, 1);
        CHECK(pixel(s, 50, 80) == 0xff0000 && cpu_ms() - t0 < 8000);
        surface_free(s);
        pdf_close(d);
    }
}

/**
 * Paints content on a page and returns the picture.
 * @param resources (const char*)
 * @param content (const char*)
 * @return (Surface*)
 */
static Surface* paint(const char* resources, const char* content) {
    Maker m = {0};
    put_page(&m, "", content);
    if (*resources) {
        m.b.n   = m.at[3];
        m.at[3] = m.b.n;
        put_obj(&m, 3,
                "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R/Resources<<%s>>>>",
                resources);
        put_stream(&m, 4, "", str_c(content));
        put_obj(&m, 5, "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>");
        put_stream(&m, 7, "/Subtype/Form/BBox[0 0 200 100]/Group<</S/Transparency/CS/DeviceGray>>",
                   S("1 g 0 0 100 100 re f"));
    }
    put_end(&m, "");
    PdfStatus st;
    PdfFile* d = open_made(&m, &st);
    CHECK(d);
    Surface* s = d ? draw_page(d, 0, 1) : surface_new(200, 100);
    pdf_close(d);
    return s;
}

/**
 * Fills, clips, colours, alpha, blend modes, shadings, patterns and soft masks.
 * @return (void)
 */
static void test_painting(void) {
    Surface* s =
        paint("", "1 0 0 rg 0 0 100 100 re f q 120 20 40 40 re W n 0 0 1 rg 0 0 200 100 re "
                  "f Q 0 1 0 RG 6 w 0 97 m 200 97 l S");
    CHECK(pixel(s, 50, 50) == 0xff0000 && pixel(s, 140, 60) == 0x0000ff &&
          pixel(s, 140, 20) == 0xffffff && pixel(s, 150, 3) == 0x00ff00);
    surface_free(s);
    s = paint("/ExtGState<</A<</ca .5>>/M<</BM/Multiply>>>>",
              "1 0 0 rg 0 0 100 100 re f /A gs 0 0 1 rg 50 0 100 100 re f q /M gs 0 1 1 rg 0 0 20 "
              "100 re f Q");
    CHECK(near(pixel(s, 75, 50), 0x7f007f, 2) && near(pixel(s, 125, 50), 0x7f7fff, 2) &&
          near(pixel(s, 10, 50), 0x7f0000, 2));
    surface_free(s);
    s = paint("/Shading<</S<</ShadingType 2/ColorSpace/DeviceRGB/Coords[0 0 200 0]/Function"
              "<</FunctionType 2/Domain[0 1]/C0[1 0 0]/C1[0 0 1]/N 1>>>>>>",
              "/S sh");
    CHECK(near(pixel(s, 2, 50), 0xfd0002, 4) && near(pixel(s, 197, 50), 0x0300fc, 4) &&
          near(pixel(s, 100, 50), 0x80007f, 4));
    surface_free(s);
    s = paint(
        "/ExtGState<</K<</SMask<</S/Luminosity/G 7 0 R>>>>/N<</SMask/None>>>>",
        "/K gs 1 0 0 rg 0 50 200 50 re f q /N gs 0 0 1 rg 0 0 200 20 re f Q 0 1 0 rg 0 20 200 "
        "30 re f");
    CHECK(pixel(s, 50, 20) == 0xff0000 && pixel(s, 150, 20) == 0xffffff);
    CHECK(pixel(s, 150, 90) == 0x0000ff);
    CHECK(pixel(s, 50, 60) == 0x00ff00 && pixel(s, 150, 60) == 0xffffff);
    surface_free(s);
    s        = paint("", "BT /F1 100 Tf 0 10 Td (I) Tj ET");
    int dark = 0;
    for (int x = 0; x < 60; x++)
        dark += pixel(s, x, 50) == 0;
    CHECK(dark >= 5 && dark < 20);
    surface_free(s);
    s = paint("", "0 1 0 0 k 0 0 50 50 re f BI /W 1 /H 1 /BPC 8 /CS /G /F /AHx ID 80> EI "
                  "0 0 1 rg 50 0 50 50 re f");
    CHECK(near(pixel(s, 75, 75), 0x0000ff, 2) && (pixel(s, 25, 75) >> 16) > 200);
    surface_free(s);
}

/**
 * Links to pages and to the web, and nothing else; the outline.
 * @return (void)
 */
static void test_links(void) {
    Maker m = {0};
    put_page(&m,
             "/Annots[<</Subtype/Link/Rect[10 10 60 30]/Dest[3 0 R/XYZ 5 40 0]>>"
             "<</Subtype/Link/Rect[70 10 90 30]/A<</S/URI/URI(https://example.com/a)>>>>"
             "<</Subtype/Link/Rect[70 40 90 60]/A<</S/URI/URI(javascript:alert\\(1\\))>>>>"
             "<</Subtype/Link/Rect[70 40 90 60]/A<</S/Launch/F(/bin/ls)>>>>"
             "<</Subtype/Link/Rect[70 40 90 60]/A<</S/JavaScript/JS(app.alert\\(1\\))>>>>]",
             hello);
    put_obj(&m, 8, "<</First 9 0 R/Last 10 0 R/Count 2>>");
    put_obj(&m, 9, "<</Title(One)/Parent 8 0 R/Next 10 0 R/Dest[3 0 R/Fit]/First 11 0 R>>");
    put_obj(&m, 10, "<</Title(Two)/Parent 8 0 R/Next 9 0 R>>");
    put_obj(&m, 11, "<</Title(Inner)/Parent 9 0 R/First 11 0 R>>");
    size_t end = m.b.n;
    m.at[1]    = end;
    put_obj(&m, 1,
            "<</Type/Catalog/Pages 2 0 R/Outlines 8 0 R/OpenAction<</S/JavaScript/JS(1)>>>>");
    put_end(&m, "");
    PdfStatus st;
    PdfFile* d = open_made(&m, &st);
    CHECK(d);
    PdfLink l[8];
    int k = pdf_links(d, 0, l, 8);
    CHECK(k >= 2);
    CHECK(l[0].to.page == 0 && l[0].to.y == 60 && l[0].r.x == 10 && l[0].r.y == 70);
    CHECK_STR(l[1].to.uri, S("https://example.com/a"));
    for (int i = 2; i < k; i++)
        CHECK(!l[i].to.uri.n && l[i].to.page < 0);
    const PdfOutline* o;
    k = pdf_contents(d, &o);
    CHECK(k == 3);
    CHECK_STR(o[0].title, S("One"));
    CHECK(o[0].to.page == 0 && o[1].level == 1 && o[2].level == 0);
    pdf_close(d);
}

/**
 * Finds a field by its place in the list and checks its value.
 * @param d (PdfFile*)
 * @param i (int)
 * @param kind (PdfFieldKind)
 * @param value (const char*)
 * @return (void)
 */
static void check_field(PdfFile* d, int i, PdfFieldKind kind, const char* value) {
    PdfField f[8];
    int n = pdf_fields(d, 0, f, 8);
    CHECK(i < n);
    if (i >= n)
        return;
    CHECK(f[i].kind == kind);
    CHECK_STR(f[i].value, str_c(value));
}

/**
 * Fields are read, filled in, drawn and saved.
 * @return (void)
 */
static void test_fields(void) {
    Maker m = {0};
    put_page(&m, "/Annots[8 0 R 9 0 R 10 0 R]", hello);
    put_obj(&m, 8, "<</Subtype/Widget/FT/Tx/T(name)/V(old)/Rect[10 10 100 30]/DA(/F1 12 Tf 0 g)>>");
    put_obj(&m, 9,
            "<</Subtype/Widget/FT/Btn/T(yes)/V/Off/AS/Off/Rect[110 10 120 20]/AP<</N<</On 7 0 "
            "R/Off 7 0 R>>>>>>");
    put_obj(&m, 10,
            "<</Subtype/Widget/FT/Ch/Ff 131072/T(c)/V(b)/Opt[(a)(b)]/Rect[130 10 180 30]"
            "/DA(/F1 12 Tf 0 g)>>");
    put_stream(&m, 7, "/Subtype/Form/BBox[0 0 10 10]", S("0 0 10 10 re f"));
    m.at[1] = m.b.n;
    put_obj(&m, 1,
            "<</Type/Catalog/Pages 2 0 R/AcroForm<</Fields[8 0 R 9 0 R 10 0 R]/DR<</Font<</F1 5 0 "
            "R>>>>>>>>");
    put_end(&m, "");
    PdfStatus st;
    PdfFile* d = open_made(&m, &st);
    CHECK(d);
    check_field(d, 0, PDF_FIELD_TEXT, "old");
    check_field(d, 1, PDF_FIELD_CHECK, "Off");
    check_field(d, 2, PDF_FIELD_CHOICE, "b");
    PdfField f[8];
    pdf_fields(d, 0, f, 8);
    CHECK(f[2].noptions == 2 && !pdf_changed(d));
    pdf_set_field(d, f[0].id, S("n\xC3\xA9w (1)"));
    pdf_set_field(d, f[1].id, S("On"));
    pdf_set_field(d, f[2].id, S("a"));
    CHECK(pdf_changed(d));
    Buf out    = {0};
    Str before = pdf_bytes(d);
    CHECK(pdf_save(d, &out) && out.n > before.n && !memcmp(out.p, before.p, before.n));
    pdf_close(d);
    d = pdf_open(&out, &st);
    CHECK(d && !pdf_changed(d));
    check_field(d, 0, PDF_FIELD_TEXT, "n\xC3\xA9w (1)");
    check_field(d, 1, PDF_FIELD_CHECK, "On");
    check_field(d, 2, PDF_FIELD_CHOICE, "a");
    Surface* s = draw_page(d, 0, 1);
    int dark   = 0;
    for (int y = 70; y < 90; y++)
        for (int x = 10; x < 100; x++)
            dark += pixel(s, x, y) < 0x808080;
    CHECK(dark > 20);
    surface_free(s);
    pdf_close(d);
}

/**
 * Encrypts or decrypts with RC4.
 * @param key (const u8*)
 * @param klen (int)
 * @param in (Str)
 * @param out (Buf*)
 * @return (void)
 */
static void rc4(const u8* key, int klen, Str in, Buf* out) {
    u8 st[256];
    for (int i = 0; i < 256; i++)
        st[i] = (u8)i;
    for (int i = 0, j = 0; i < 256; i++) {
        j     = (j + st[i] + key[i % klen]) & 255;
        u8 t  = st[i];
        st[i] = st[j];
        st[j] = t;
    }
    int i = 0, j = 0;
    for (size_t k = 0; k < in.n; k++) {
        i     = (i + 1) & 255;
        j     = (j + st[i]) & 255;
        u8 t  = st[i];
        st[i] = st[j];
        st[j] = t;
        buf_putc(out, (char)((u8)in.p[k] ^ st[(st[i] + st[j]) & 255]));
    }
}

/**
 * Hashes with MD5.
 * @param in (Str)
 * @param out (u8[16])
 * @return (void)
 */
static void md5(Str in, u8 out[16]) { EVP_Digest(in.p, in.n, out, NULL, EVP_md5(), NULL); }

static const u8 pad[] = "\x28\xBF\x4E\x5E\x4E\x75\x8A\x41\x64\x00\x4E\x56\xFF\xFA\x01\x08"
                        "\x2E\x2E\x00\xB6\xD0\x68\x3E\x80\x2F\x0C\xA9\xFE\x64\x53\x69\x7A";

/**
 * Writes a catalog anew whose form has the font that filled fields are drawn with.
 * @param m (Maker*)
 * @return (void)
 */
static void put_form(Maker* m) {
    m->at[1] = m->b.n;
    put_obj(m, 1, "<</Type/Catalog/Pages 2 0 R/AcroForm<</DR<</Font<</Helv 5 0 R>>>>>>>>");
}

/**
 * Fills the one field of an unlocked file with a password, saves it and reads it back.
 * @param d (PdfFile*)
 * @param password (const char*)
 * @return (void)
 */
static void check_saved(PdfFile* d, const char* password) {
    PdfField f[2];
    CHECK(pdf_fields(d, 0, f, 2) == 1);
    pdf_set_field(d, f[0].id, S("secret words"));
    Buf out    = {0};
    Str before = pdf_bytes(d);
    CHECK(pdf_save(d, &out) && out.n > before.n && !memcmp(out.p, before.p, before.n));
    CHECK(str_find(buf_str(&out), S("secret words")) < 0);
    CHECK(str_find(buf_str(&out), S("7365637265742077")) < 0);
    CHECK(str_find(str_sub(buf_str(&out), before.n, out.n), S("6669656c64")) < 0);
    PdfStatus st;
    PdfFile* again = pdf_open(&out, &st);
    CHECK(again && st == PDF_LOCKED && pdf_unlock(again, str_c(password)));
    check_field(again, 0, PDF_FIELD_TEXT, "secret words");
    Surface* page = draw_page(again, 0, 1);
    int dark      = 0;
    for (int y = 70; y < 90; y++)
        for (int x = 10; x < 100; x++)
            dark += pixel(page, x, y) < 0x808080;
    CHECK(dark > 20);
    surface_free(page);
    pdf_close(again);
}

/**
 * Encrypts one block or more with AES-256 in CBC mode and a zero start.
 * @param key (const u8*)
 * @param in (const u8*)
 * @param n (int) a multiple of 16
 * @param out (u8*)
 * @return (void)
 */
static void aes256(const u8* key, const u8* in, int n, u8* out) {
    static const u8 zero[16] = {0};
    EVP_CIPHER_CTX* c        = EVP_CIPHER_CTX_new();
    int got                  = 0;
    EVP_EncryptInit_ex(c, EVP_aes_256_cbc(), NULL, key, zero);
    EVP_CIPHER_CTX_set_padding(c, 0);
    EVP_EncryptUpdate(c, out, &got, in, n);
    EVP_CIPHER_CTX_free(c);
}

/**
 * A file with AES-256 (revision 5), whose user password is "pw".
 * @return (void)
 */
static void test_password_aes(void) {
    u8 file[32], u[48], ue[32], half[32];
    for (int i = 0; i < 32; i++)
        file[i] = (u8)(i * 7 + 1);
    EVP_Digest("pwsaltsalt", 10, u, NULL, EVP_sha256(), NULL);
    memcpy(u + 32, "saltsaltkeysalt!", 16);
    EVP_Digest("pwkeysalt!", 10, half, NULL, EVP_sha256(), NULL);
    aes256(half, file, 32, ue);
    Buf t = {0};
    buf_puts(&t, S("/ID[<4944><4944>]/Encrypt<</Filter/Standard/V 5/R 5/P -4"
                   "/CF<</StdCF<</CFM/AESV3>>>>/StmF/StdCF/StrF/StdCF/O<00>/U<"));
    for (int i = 0; i < 48; i++)
        buf_printf(&t, "%02x", u[i]);
    buf_puts(&t, S(">/UE<"));
    for (int i = 0; i < 32; i++)
        buf_printf(&t, "%02x", ue[i]);
    buf_puts(&t, S(">>>"));
    buf_putc(&t, 0);
    Maker m = {0};
    put_page(&m, "/Annots[8 0 R]", "");
    put_obj(&m, 8, "<</Subtype/Widget/FT/Tx/Rect[10 10 100 30]>>");
    put_form(&m);
    put_end(&m, t.p);
    PdfStatus st;
    PdfFile* d = open_made(&m, &st);
    CHECK(d && st == PDF_LOCKED && pdf_unlock(d, S("pw")));
    check_saved(d, "pw");
    pdf_close(d);
    buf_free(&t);
}

/**
 * A file with 40-bit RC4 (algorithms 2, 3 and 4 of ISO 32000), whose user password is "pw".
 * @return (void)
 */
static void test_password(void) {
    u8 user[32], hash[16], owner[32], key[16];
    memcpy(user, "pw", 2);
    memcpy(user + 2, pad, 30);
    md5(str_n((const char*)user, 32), hash);
    Buf o = {0}, k = {0}, u = {0}, data = {0};
    rc4(hash, 5, str_n((const char*)user, 32), &o);
    memcpy(owner, o.p, 32);
    buf_put(&k, user, 32);
    buf_put(&k, owner, 32);
    buf_put(&k, "\xFC\xFF\xFF\xFF", 4);
    buf_put(&k, "ID", 2);
    md5(buf_str(&k), key);
    rc4(key, 5, str_n((const char*)pad, 32), &u);
    k.n = 0;
    buf_put(&k, key, 5);
    buf_put(&k, "\4\0\0\0\0", 5);
    md5(buf_str(&k), hash);
    rc4(hash, 10, str_c(hello), &data);
    Buf named = {0};
    k.n       = 0;
    buf_put(&k, key, 5);
    buf_put(&k, "\10\0\0\0\0", 5);
    md5(buf_str(&k), hash);
    rc4(hash, 10, S("a field"), &named);
    char title[32] = {0};
    for (size_t i = 0; i < named.n; i++)
        snprintf(title + 2 * i, 3, "%02x", (u8)named.p[i]);
    Maker m = {0};
    put_page(&m, "/Annots[8 0 R]", "");
    m.b.n   = m.at[4];
    m.at[6] = 0;
    put_stream(&m, 4, "", buf_str(&data));
    put_obj(&m, 5, "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>");
    put_form(&m);
    put_obj(&m, 8, "<</Subtype/Widget/FT/Tx/T<%s>/Rect[10 10 100 30]>>", title);
    Buf t = {0};
    buf_puts(&t, S("/ID[<4944><4944>]/Encrypt<</Filter/Standard/V 1/R 2/P -4/O<"));
    for (int i = 0; i < 32; i++)
        buf_printf(&t, "%02x", owner[i]);
    buf_puts(&t, S(">/U<"));
    for (int i = 0; i < 32; i++)
        buf_printf(&t, "%02x", (u8)u.p[i]);
    buf_puts(&t, S(">>>"));
    buf_putc(&t, 0);
    put_end(&m, t.p);
    PdfStatus st;
    PdfFile* d = open_made(&m, &st);
    CHECK(d && st == PDF_LOCKED);
    Buf none = text_of(d, 0);
    CHECK(!none.n);
    buf_free(&none);
    CHECK(!pdf_unlock(d, S("wrong")) && !pdf_unlock(d, S("")));
    CHECK(pdf_unlock(d, S("pw")));
    CHECK(pdf_page_count(d) == 1);
    Buf b = text_of(d, 0);
    CHECK_STR(str_trim(buf_str(&b)), S("Hello PDF"));
    buf_free(&b);
    check_saved(d, "pw");
    pdf_close(d);
    buf_free(&named);
    buf_free(&o);
    buf_free(&k);
    buf_free(&u);
    buf_free(&data);
    buf_free(&t);
}

/**
 * Opens a hostile file and does all there is with it, within seconds of processor time.
 * @param m (Maker*)
 * @param what (const char*)
 * @return (void)
 */
static void survive(Maker* m, const char* what) {
    f64 t0 = cpu_ms();
    PdfStatus st;
    PdfFile* d = open_made(m, &st);
    if (d) {
        surface_free(draw_page(d, 0, 1));
        pdf_text_free(pdf_text(d, 0));
        const PdfOutline* o;
        pdf_contents(d, &o);
        PdfLink l[4];
        pdf_links(d, 0, l, 4);
        pdf_close(d);
    }
    f64 took = cpu_ms() - t0;
    if (took > 30000)
        fprintf(stderr, "%s took %.0f ms\n", what, took);
    CHECK(took < 30000);
}

/**
 * Files that ask for more than anybody has.
 * @return (void)
 */
static void test_hostile(void) {
    Maker m = {0};
    put_page(&m, "", "/X1 Do");
    put_stream(&m, 7, "/Subtype/Form/BBox[0 0 200 100]/Resources<</XObject<</X1 7 0 R>>>>",
               S("/X1 Do /X1 Do /X1 Do"));
    put_end(&m, "");
    survive(&m, "a form that calls itself");

    put_page(&m, "", "q 100 0 0 100 0 0 cm /X1 Do Q");
    put_stream(&m, 7,
               "/Subtype/Image/Width 1/Height 1/BitsPerComponent 8/ColorSpace/DeviceGray"
               "/Mask 7 0 R",
               S("x"));
    put_end(&m, "");
    survive(&m, "a picture that is its own mask");

    put_page(&m, "", "q 100 0 0 100 0 0 cm /X1 Do Q");
    put_stream(&m, 7,
               "/Subtype/Image/Width 2/Height 1/BitsPerComponent 8/Decode[0 1e39]"
               "/ColorSpace[/Indexed/DeviceRGB 255<00>]",
               S("\0x"));
    put_end(&m, "");
    survive(&m, "colours whose number is none");

    put_obj(&m, 1, "<</Type/Catalog/Pages 2 0 R>>");
    put_obj(&m, 2, "<</Type/Pages/Kids[2 0 R 2 0 R 3 0 R]/Count 2000000000>>");
    put_obj(&m, 3, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 1e30 -1e30]/Contents 3 0 R>>");
    put_end(&m, "");
    survive(&m, "a page tree in a ring");

    put_page(&m, "", "");
    m.b.n    = m.at[4];
    m.at[6]  = 0;
    Buf deep = {0};
    for (int i = 0; i < 200000; i++)
        buf_putc(&deep, '[');
    put_stream(&m, 4, "", buf_str(&deep));
    put_end(&m, "");
    survive(&m, "arrays in arrays");
    deep.n = 0;
    for (int i = 0; i < 100000; i++)
        buf_puts(&deep, S("q "));
    buf_puts(&deep,
             S("1 0 0 1 1e38 1e38 cm 1e38 w 0 0 m 1e38 1e38 l S [1e-30] 0 d 0 0 m 200 100 l S "));
    put_page(&m, "", "");
    m.b.n   = m.at[4];
    m.at[6] = 0;
    put_stream(&m, 4, "", buf_str(&deep));
    put_end(&m, "");
    survive(&m, "states and numbers without end");

    deep.n = 0;
    Buf z  = {0};
    for (int i = 0; i < 1 << 20; i++)
        buf_puts(&deep, S("0 0 200 100 re f "));
    deflate_zlib(buf_str(&deep), &z);
    put_page(&m, "", "");
    m.b.n   = m.at[4];
    m.at[6] = 0;
    put_stream(&m, 4, "/Filter/FlateDecode", buf_str(&z));
    put_end(&m, "");
    survive(&m, "a million fills");
    buf_free(&deep);
    buf_free(&z);

    put_page(&m, "", "q 100 0 0 100 0 0 cm /X1 Do Q");
    put_stream(&m, 7,
               "/Subtype/Image/Width 2000000000/Height 2000000000/BitsPerComponent 16"
               "/ColorSpace/DeviceCMYK",
               S("x"));
    put_end(&m, "");
    survive(&m, "a picture of two thousand million pixels");
}

/**
 * Runs all of it.
 * @return (int)
 */
int main(void) {
    test_basics();
    test_repair();
    test_xref_stream();
    test_filters();
    test_pictures();
    test_odd_jpx();
    test_odd_jbig2();
    test_huge_pictures();
    test_painting();
    test_links();
    test_fields();
    test_password();
    test_password_aes();
    test_hostile();
    TEST_DONE();
}
