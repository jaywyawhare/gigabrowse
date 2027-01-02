#ifndef PDFREAD_INTERNAL_H
#define PDFREAD_INTERNAL_H
#include "pdfread.h"
#include "text.h"
#include <math.h>
#include <stdio.h>

#define MAX_NEST 64
#define MAX_OBJECTS (1u << 23)
#define MAX_STREAM (256u << 20)
#define MAX_MEMORY (768u << 20)
#define MAX_PIXELS (64u << 20)
#define MAX_COMPONENTS 32
#ifndef PAGE_LIMIT_MS
#define PAGE_LIMIT_MS 20000.0
#endif

typedef enum {
    PO_NULL,
    PO_BOOL,
    PO_INT,
    PO_REAL,
    PO_STRING,
    PO_NAME,
    PO_ARRAY,
    PO_DICT,
    PO_STREAM,
    PO_REF,
    PO_WORD,
    PO_END
} ObjKind;

typedef struct Obj Obj;

typedef struct StreamObj {
    Obj* dict;
    Str raw;
    u32 num, gen;
    bool plain;
} StreamObj;

struct Obj {
    u8 kind;
    u16 gen;
    u32 n;

    union {
        bool b;
        i64 i;
        f64 r;
        const char* s;
        Obj* v;
        StreamObj* st;
    };
};

typedef struct XEnt {
    u64 at;
    u32 gen;
    u8 type;
    bool busy;
    Obj* obj;
} XEnt;

typedef struct Crypt Crypt;
typedef struct PdfFont PdfFont;
typedef struct ColorSpace ColorSpace;
typedef struct Function Function;

typedef struct PdfPage {
    Obj dict, resources;
    u32 num;
    Rect box;
    int rotate;
    f32 unit;
} PdfPage;

typedef struct ObjStm {
    u32 num;
    Buf data;
    u32 n;
    u32 first;
    u32* index;
} ObjStm;

typedef struct CachedImage {
    u32 num;
    int shrink;
    Color fill;
    Surface* s;
    u32 used;
} CachedImage;

struct PdfFile {
    const PdfElsewhere* away;
    void* there;
    Buf data;
    Arena mem;
    XEnt* x;
    u32 nx;
    Obj trailer;
    Crypt* crypt;
    bool repaired, locked;
    VEC(ObjStm*) objstms;
    VEC(PdfPage) pages;
    u32* page_at;
    u32 npage_at;
    VEC(PdfFont*) fonts;
    VEC(CachedImage) images;
    size_t image_bytes;
    u32 clock;
    VEC(PdfOutline) outline;
    bool outline_ready;
    VEC(Obj) fields;
    Str title;
    bool title_ready;
    f64 deadline;
};

typedef struct Lexer {
    const u8 *p, *end;
    Arena* mem;
    const PdfFile* d;
    u32 num, gen;
} Lexer;

Obj lex(Lexer* l);
Obj parse(Lexer* l, bool refs);
bool obj_is(Obj o, const char* name);
Str obj_str(Obj o);
Obj obj_raw(Obj dict, const char* key);
f64 obj_num(Obj o, f64 other);
int obj_int(Obj o, int other);
Obj obj_name(const char* z);

Obj pdf_resolve(PdfFile* d, Obj o);
Obj pdf_get(PdfFile* d, Obj dict, const char* key);
Obj pdf_at(PdfFile* d, Obj array, u32 i);
int pdf_numbers(PdfFile* d, Obj array, f32* out, int max);
Obj pdf_object(PdfFile* d, u32 num);
bool xref_load(PdfFile* d);
void xref_repair(PdfFile* d);
void objstms_free(PdfFile* d);

bool crypt_open(PdfFile* d);
bool crypt_try(PdfFile* d, Str password);
bool crypt_seal(const PdfFile* d, u32 num, bool stream, Str in, Buf* out);
void crypt_string(const PdfFile* d, u32 num, u32 gen, Str in, Buf* out);
void crypt_stream(PdfFile* d, const StreamObj* s, Str in, Buf* out);
bool crypt_ready(const PdfFile* d);

typedef struct Codec {
    Str name;
    Obj parms;
} Codec;

bool pdf_decode(PdfFile* d, Obj stream, Buf* out);
bool pdf_decode_until_image(PdfFile* d, Obj stream, Buf* out, Codec* left);
void ccitt_decode(Str in, int k, int cols, int rows, bool byte_align, bool black_is_1, Buf* out);
bool jbig2_decode(Str globals, Str in, int w, int h, Buf* out);

typedef struct JpxImage {
    int w, h, n;
    u8* px;
    int space;
} JpxImage;

bool jpx_decode(Str in, JpxImage* out);

Function* function_new(PdfFile* d, Obj o);
int function_outputs(const Function* f);
void function_eval(const Function* f, const f32* in, int nin, f32* out, int max);
void function_free(Function* f);

typedef enum { CS_GRAY, CS_RGB, CS_CMYK, CS_LAB, CS_INDEXED, CS_TINT, CS_PATTERN, CS_CAL } CsKind;

struct ColorSpace {
    CsKind kind;
    int n;
    ColorSpace* base;
    Function* tint;
    u8* table;
    int hival;
    f32 white[3], range[4];
    bool none;
    f32 gamma[3], matrix[9];
};

ColorSpace* cs_new(PdfFile* d, Obj o, Obj resources);
ColorSpace* cs_device(int n);
void cs_free(ColorSpace* cs);
void cs_initial(const ColorSpace* cs, f32* c);
Color cs_color(const ColorSpace* cs, const f32* c);
void cs_decode_default(const ColorSpace* cs, int bits, f32* lo_hi);
Color cmyk_color(f32 c, f32 m, f32 y, f32 k);

Surface* pdf_image(PdfFile* d, Obj stream, Obj resources, Color fill, int shrink);
Surface* pdf_inline_image(PdfFile* d, Obj dict, Str data, Obj resources, Color fill);
void images_free_all(PdfFile* d);

u32 glyph_name_cp(Str name);
const char* cp_glyph_name(u32 cp);
const u16* encoding_named(Str name);
const u16* encoding_standard(void);
const u16* encoding_symbol(bool dingbats);

typedef struct CMap CMap;
CMap* cmap_new(PdfFile* d, Obj o, int depth);
CMap* cmap_parse(Str text);
void cmap_to_cids(CMap* m);
void cmap_free(CMap* m);
bool cmap_vertical(const CMap* m);
bool cmap_legacy(const CMap* m);
int cmap_next(const CMap* m, Str s, u32* code);
u32 cmap_cid(const CMap* m, u32 code, int len);
int cmap_unicode(const CMap* m, u32 code, u32* out, int max);

typedef struct FontProgram {
    Font* font;
    char** names;
    u16* cids;
    int nglyphs;
    u32 encoding[256];
    bool has_encoding;
} FontProgram;

bool fontfile_load(FontProgram* fp, Str data);
void fontfile_free(FontProgram* fp);
int fontfile_glyph(const FontProgram* fp, Str name);
bool type1_load(FontProgram* fp, Str data);
u32 truetype_glyph(Str file, u32 code, u32 cp);
bool truetype_has_symbols(Str file);

typedef struct FontChar {
    u32 code;
    int len;
    Font* font;
    u32 gid;
    f32 width;
    f32 vx, vy;
    f32 stretch;
    u32 cp[4];
    int ncp;
    bool space;
} FontChar;

struct PdfFont {
    uintptr_t key;
    bool type3, composite, vertical;
    FontProgram prog;
    Font* sub[256];
    FontStack* stack;
    f32 bold, skew;
    f32 width[256];
    u32 gid[256], cp[256];
    CMap *encoding, *to_unicode;
    bool codes_are_unicode;
    bool codes_are_glyphs;
    f32 default_width, default_vy, default_w1;
    f32* cid_width;
    u32 ncid_width;
    u16* cid_gid;
    u32 ncid_gid;
    f32 ascent, descent;
    Obj procs[256];
    Mat matrix;
    Obj resources;
};

PdfFont* pdf_font(PdfFile* d, Obj dict_or_ref);
void pdf_font_free(PdfFont* f);
int font_next(const PdfFont* f, Str s, FontChar* c);

void shade_fill(PdfFile* d, Canvas* c, Obj shading, Obj resources, Mat to_user, f32 alpha,
                bool background);

typedef void GlyphSink(void* ud, const FontChar* c, Mat m, const PdfFont* f, f32 advance);
void pdf_walk_text(PdfFile* d, int page, GlyphSink* sink, void* ud);
Mat page_matrix(const PdfPage* p);

void pages_load(PdfFile* d);
void pdf_text_string(Str s, Buf* out);
Obj field_value(PdfFile* d, u32 id, Obj other);
int page_of_num(const PdfFile* d, u32 num);
bool pdf_rect(PdfFile* d, Obj o, const char* key, Rect* r);
Obj inherited(PdfFile* d, Obj node, const char* key);

bool field_changed(const PdfFile* d, u32 id);
Obj field_look(PdfFile* d, Obj widget, u32 num);

/**
 * Turn a number that a file has a say in into a place from 0 to last; one that is none counts as 0.
 * @param v (f32)
 * @param last (int)
 * @return (int)
 */
static inline int place_at(f32 v, int last) { return v > 0 ? v < (f32)last ? (int)v : last : 0; }

/**
 * Tell whether the work at hand has taken too long.
 * @param d (const PdfFile*)
 * @return (bool)
 */
static inline bool pdf_late(const PdfFile* d) { return d->deadline > 0 && now_ms() > d->deadline; }

/**
 * Give a number of a file as an int: the nearest there is, 0 for what is no number.
 * @param v (f32)
 * @return (int)
 */
static inline int whole(f32 v) { return isnan(v) ? 0 : (int)CLAMP(v, -2147483000.f, 2147483000.f); }
#endif
