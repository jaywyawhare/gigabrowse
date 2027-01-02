#include "internal.h"

/**
 * Tell whether the user changed a field.
 * @param d (const PdfFile*)
 * @param id (u32)
 * @return (bool)
 */
bool field_changed(const PdfFile* d, u32 id) {
    for (size_t i = 0; i + 1 < d->fields.n; i += 2)
        if (d->fields.p[i].i == id)
            return true;
    return false;
}

/**
 * Return what the user made of a field, or the value it has in the file.
 * @param d (PdfFile*)
 * @param id (u32)
 * @param other (Obj)
 * @return (Obj)
 */
Obj field_value(PdfFile* d, u32 id, Obj other) {
    for (size_t i = 0; i + 1 < d->fields.n; i += 2)
        if (d->fields.p[i].i == id)
            return d->fields.p[i + 1];
    return other;
}

/**
 * Tell whether a field changed since the document was opened.
 * @param d (const PdfFile*)
 * @return (bool)
 */
bool pdf_changed(const PdfFile* d) {
    return d->away ? d->away->changed(d->there) : d->fields.n > 0;
}

/**
 * Return a string or name with its own copy of the bytes.
 * @param d (PdfFile*)
 * @param kind (ObjKind)
 * @param s (Str)
 * @return (Obj)
 */
static Obj text_obj(PdfFile* d, ObjKind kind, Str s) {
    s = arena_str(&d->mem, s);
    return (Obj){.kind = kind, .n = (u32)s.n, .s = s.p};
}

/**
 * Encode text for a text string: as it is when it is plain, else in UTF-16.
 * @param d (PdfFile*)
 * @param s (Str)
 * @return (Obj)
 */
static Obj encode_text(PdfFile* d, Str s) {
    bool plain = true;
    for (size_t i = 0; i < s.n; i++)
        plain = plain && (u8)s.p[i] < 127 && ((u8)s.p[i] >= 32 || s.p[i] == '\n');
    if (plain)
        return text_obj(d, PO_STRING, s);
    size_t n = utf8_to_utf16_len(s);
    u16* u   = xreallocarray(NULL, n + 1, sizeof *u);
    n        = utf8_to_utf16(s, u);
    Buf b    = {0};
    buf_puts(&b, S("\xfe\xff"));
    for (size_t i = 0; i < n; i++) {
        buf_putc(&b, (char)(u[i] >> 8));
        buf_putc(&b, (char)u[i]);
    }
    Obj o = text_obj(d, PO_STRING, buf_str(&b));
    buf_free(&b);
    free(u);
    return o;
}

/**
 * Tell whether a field is a button.
 * @param d (PdfFile*)
 * @param id (u32)
 * @return (bool)
 */
static bool is_button(PdfFile* d, u32 id) {
    return obj_is(inherited(d, pdf_object(d, id), "FT"), "Btn");
}

/**
 * Change the value of a field.
 * @param d (PdfFile*)
 * @param id (u32)
 * @param value (Str)
 * @return (void)
 */
void pdf_set_field(PdfFile* d, u32 id, Str value) {
    if (d->away) {
        d->away->set_field(d->there, id, value);
        return;
    }
    if (d->locked || pdf_object(d, id).kind != PO_DICT || value.n > 1 << 20)
        return;
    Obj v =
        is_button(d, id) ? text_obj(d, PO_NAME, value.n ? value : S("Off")) : encode_text(d, value);
    for (size_t i = 0; i + 1 < d->fields.n; i += 2)
        if (d->fields.p[i].i == id) {
            d->fields.p[i + 1] = v;
            return;
        }
    vec_push(&d->fields, (Obj){.kind = PO_INT, .i = id});
    vec_push(&d->fields, v);
}

/**
 * Return the number of the field a widget belongs to.
 * @param d (PdfFile*)
 * @param widget (Obj)
 * @param num (u32)
 * @return (u32)
 */
static u32 field_number(PdfFile* d, Obj widget, u32 num) {
    for (int i = 0; i < MAX_NEST; i++) {
        Obj up = obj_raw(widget, "Parent");
        if (obj_raw(widget, "T").kind != PO_NULL || up.kind != PO_REF)
            break;
        num    = up.n;
        widget = pdf_resolve(d, up);
    }
    return num;
}

/**
 * Append a line of text as a string in the encoding of the standard fonts.
 * @param out (Buf*)
 * @param s (Str)
 * @return (void)
 */
static void put_shown(Buf* out, Str s) {
    buf_putc(out, '(');
    const char *p = s.p, *end = p + s.n;
    while (p < end) {
        u32 cp = utf8_next(&p, end);
        if (cp >= 256 || cp < 32 || (cp >= 127 && cp < 160))
            cp = cp == 0x20ac ? 0x80 : cp == 0x2019 ? 0x92 : cp == 0x2013 ? 0x96 : '?';
        if (cp == '(' || cp == ')' || cp == '\\')
            buf_putc(out, '\\');
        buf_putc(out, (char)cp);
    }
    buf_puts(out, S(") Tj\n"));
}

/**
 * Copy the operators of a default appearance with the size of its font filled in.
 * @param d (PdfFile*)
 * @param out (Buf*)
 * @param da (Str)
 * @param size (f32)
 * @return (void)
 */
static void put_style(PdfFile* d, Buf* out, Str da, f32 size) {
    Arena mem = {0};
    Lexer l   = {.p = (const u8*)da.p, .end = (const u8*)da.p + da.n, .mem = &mem};
    Obj arg[8];
    int n      = 0;
    bool fonts = false;
    for (Obj o; (o = lex(&l)).kind != PO_END;) {
        if (o.kind != PO_WORD) {
            if (n < 8)
                arg[n++] = o;
            continue;
        }
        if (obj_is(o, "Tf") && n >= 2 && arg[n - 2].kind == PO_NAME) {
            buf_printf(out, "/" STR_FMT " %.2f Tf\n", STR_ARG(obj_str(arg[n - 2])), (f64)size);
            fonts = true;
        } else if (obj_is(o, "g") || obj_is(o, "rg") || obj_is(o, "k")) {
            for (int i = 0; i < n; i++)
                buf_printf(out, "%.4f ", obj_num(arg[i], 0));
            buf_printf(out, STR_FMT "\n", STR_ARG(obj_str(o)));
        }
        n = 0;
    }
    if (!fonts)
        buf_printf(out, "/Helv %.2f Tf\n", (f64)size);
    arena_free(&mem);
}

/**
 * Return the size in a default appearance, or 0.
 * @param da (Str)
 * @return (f32)
 */
static f32 size_of(Str da) {
    ptrdiff_t tf = str_find(da, S(" Tf"));
    size_t end = tf < 0 ? 0 : (size_t)tf, at = end;
    while (at && da.p[at - 1] != ' ')
        at--;
    char z[32];
    snprintf(z, sizeof z, STR_FMT, STR_ARG(str_sub(da, at, end)));
    return CLAMP((f32)atof(z), 0, 1000);
}

/**
 * Write the operators that show the value of a text or choice field in a box of w times h.
 * @param d (PdfFile*)
 * @param widget (Obj)
 * @param value (Str)
 * @param w (f32)
 * @param h (f32)
 * @param out (Buf*)
 * @return (void)
 */
static void write_look(PdfFile* d, Obj widget, Str value, f32 w, f32 h, Buf* out) {
    Obj form   = pdf_get(d, pdf_get(d, d->trailer, "Root"), "AcroForm");
    int flags  = obj_int(inherited(d, widget, "Ff"), 0);
    bool lines = flags & 1 << 12 && obj_is(inherited(d, widget, "FT"), "Tx");
    Obj da     = inherited(d, widget, "DA");
    if (da.kind != PO_STRING)
        da = pdf_get(d, form, "DA");
    f32 size = size_of(obj_str(da));
    if (size <= 0)
        size = lines ? 12 : CLAMP(h * 0.65f, 4, 12);
    f32 y = lines ? h - size - 2 : (h - size) / 2 + size * 0.22f;
    buf_printf(out, "/Tx BMC q 1 1 %.2f %.2f re W n BT\n", (f64)MAX(w - 2, 1), (f64)MAX(h - 2, 1));
    put_style(d, out, obj_str(da), size);
    buf_printf(out, "%.2f TL 2 %.2f Td\n", (f64)size * 1.15, (f64)y);
    if (flags & 1 << 13)
        value = (Str){0};
    while (value.n) {
        ptrdiff_t nl = lines ? str_find_ch(value, '\n') : -1;
        put_shown(out, nl < 0 ? value : str_sub(value, 0, (size_t)nl));
        buf_puts(out, S("T*\n"));
        value = nl < 0 ? (Str){0} : str_sub(value, (size_t)nl + 1, value.n);
    }
    buf_puts(out, S("ET Q EMC\n"));
}

/**
 * Make a dictionary from keys and values that lie one after the other.
 * @param d (PdfFile*)
 * @param v (const Obj*)
 * @param pairs (u32)
 * @return (Obj)
 */
static Obj make_dict(PdfFile* d, const Obj* v, u32 pairs) {
    Obj* c = arena_array(&d->mem, Obj, 2 * (size_t)pairs);
    memcpy(c, v, 2 * (size_t)pairs * sizeof *c);
    return (Obj){.kind = PO_DICT, .n = pairs, .v = c};
}

/**
 * Make the appearance of a field that the user changed: a form as if it came from the file.
 * @param d (PdfFile*)
 * @param widget (Obj)
 * @param num (u32)
 * @return (Obj)
 */
Obj field_look(PdfFile* d, Obj widget, u32 num) {
    u32 id = field_number(d, widget, num);
    if (!d->fields.n || !field_changed(d, id))
        return (Obj){0};
    Obj v = field_value(d, id, (Obj){0}), ap = pdf_get(d, pdf_get(d, widget, "AP"), "N");
    if (is_button(d, id)) {
        char z[128];
        snprintf(z, sizeof z, STR_FMT, STR_ARG(str_sub(obj_str(v), 0, 127)));
        return pdf_get(d, ap, obj_raw(ap, z).kind == PO_NULL ? "Off" : z);
    }
    Rect r;
    if (!pdf_rect(d, widget, "Rect", &r))
        return (Obj){0};
    Buf text = {0}, look = {0};
    pdf_text_string(obj_str(v), &text);
    write_look(d, widget, buf_str(&text), r.w, r.h, &look);
    Obj* box = arena_array(&d->mem, Obj, 4);
    for (int i = 0; i < 4; i++)
        box[i] = (Obj){.kind = PO_REAL, .r = i == 2 ? r.w : i == 3 ? r.h : 0};
    Obj form      = pdf_get(d, pdf_get(d, d->trailer, "Root"), "AcroForm");
    Obj entries[] = {obj_name("Subtype"),   obj_name("Form"),
                     obj_name("BBox"),      {.kind = PO_ARRAY, .n = 4, .v = box},
                     obj_name("Resources"), pdf_get(d, form, "DR"),
                     obj_name("Length"),    {.kind = PO_INT, .i = (i64)look.n}};
    StreamObj* s  = arena_new(&d->mem, StreamObj);
    s->dict       = arena_new(&d->mem, Obj);
    *s->dict      = make_dict(d, entries, 4);
    s->raw        = arena_str(&d->mem, buf_str(&look));
    s->plain      = true;
    buf_free(&text);
    buf_free(&look);
    return (Obj){.kind = PO_STREAM, .st = s};
}

/**
 * Write an object as it stands in a file.
 * @param out (Buf*)
 * @param o (Obj)
 * @param depth (int)
 * @param lock (const PdfFile*) whose encryption the strings get, or NULL
 * @param num (u32) of the object that it is written in
 * @return (bool) false when a string could not be encrypted
 */
static bool put_obj(Buf* out, Obj o, int depth, const PdfFile* lock, u32 num) {
    bool ok    = true;
    Buf sealed = {0};
    if (depth > 2 * MAX_NEST)
        o = (Obj){0};
    switch (o.kind) {
    case PO_BOOL:
        buf_puts(out, o.b ? S("true") : S("false"));
        break;
    case PO_INT:
        buf_printf(out, "%lld", (long long)o.i);
        break;
    case PO_REAL:
        buf_printf(out, "%.5f", o.r);
        break;
    case PO_REF:
        buf_printf(out, "%u %u R", o.n, o.gen);
        break;
    case PO_STRING: {
        Str s = str_n(o.s, o.n);
        if (lock) {
            ok = crypt_seal(lock, num, false, s, &sealed);
            s  = buf_str(&sealed);
        }
        buf_putc(out, '<');
        for (size_t i = 0; i < s.n; i++)
            buf_printf(out, "%02x", (u8)s.p[i]);
        buf_putc(out, '>');
        break;
    }
    case PO_NAME:
        buf_putc(out, '/');
        for (u32 i = 0; i < o.n; i++)
            if (ch_alpha(o.s[i]) || ch_digit(o.s[i]) || strchr("-_+.", o.s[i]))
                buf_putc(out, o.s[i]);
            else
                buf_printf(out, "#%02x", (u8)o.s[i]);
        break;
    case PO_ARRAY:
        buf_putc(out, '[');
        for (u32 i = 0; i < o.n; i++) {
            ok &= put_obj(out, o.v[i], depth + 1, lock, num);
            buf_putc(out, ' ');
        }
        buf_putc(out, ']');
        break;
    case PO_DICT:
        buf_puts(out, S("<<"));
        for (u32 i = 0; i < o.n; i++) {
            ok &= put_obj(out, o.v[2 * i], depth + 1, lock, num);
            buf_putc(out, ' ');
            ok &= put_obj(out, o.v[2 * i + 1], depth + 1, lock, num);
        }
        buf_puts(out, S(">>"));
        break;
    default:
        buf_puts(out, S("null"));
    }
    buf_free(&sealed);
    return ok;
}

/**
 * Return a dictionary with one entry changed or added.
 * @param d (PdfFile*)
 * @param dict (Obj)
 * @param key (const char*)
 * @param value (Obj)
 * @return (Obj)
 */
static Obj with(PdfFile* d, Obj dict, const char* key, Obj value) {
    Obj* v = arena_array(&d->mem, Obj, 2 * (size_t)dict.n + 2);
    u32 n  = 0;
    for (u32 i = 0; i < dict.n; i++)
        if (!obj_is(dict.v[2 * i], key)) {
            v[2 * n]       = dict.v[2 * i];
            v[2 * n++ + 1] = dict.v[2 * i + 1];
        }
    v[2 * n]       = obj_name(key);
    v[2 * n++ + 1] = value;
    return (Obj){.kind = PO_DICT, .n = n, .v = v};
}

typedef struct Added {
    u32 num;
    u64 at;
} Added;

typedef struct Writer {
    PdfFile* d;
    Buf* out;
    VEC(Added) added;
    u32 next;
    bool failed;
} Writer;

/**
 * Add an object to the file.
 * @param w (Writer*)
 * @param num (u32)
 * @param o (Obj)
 * @return (void)
 */
static void put_object(Writer* w, u32 num, Obj o) {
    vec_push(&w->added, (Added){num, w->out->n});
    buf_printf(w->out, "%u 0 obj\n", num);
    const PdfFile* lock = w->d->crypt ? w->d : NULL;
    if (o.kind == PO_STREAM) {
        Str raw    = o.st->raw;
        Buf sealed = {0};
        Obj dict   = *o.st->dict;
        if (lock) {
            w->failed |= !crypt_seal(lock, num, true, raw, &sealed);
            raw  = buf_str(&sealed);
            dict = with(w->d, dict, "Length", (Obj){.kind = PO_INT, .i = (i64)raw.n});
        }
        w->failed |= !put_obj(w->out, dict, 0, lock, num);
        buf_puts(w->out, S("\nstream\n"));
        buf_puts(w->out, raw);
        buf_puts(w->out, S("\nendstream"));
        buf_free(&sealed);
    } else
        w->failed |= !put_obj(w->out, o, 0, lock, num);
    buf_puts(w->out, S("\nendobj\n"));
}

/**
 * Write a widget with the look of its new value, and that value when it is the field itself.
 * @param w (Writer*)
 * @param num (u32)
 * @return (void)
 */
static void put_widget(Writer* w, u32 num) {
    PdfFile* d = w->d;
    Obj widget = pdf_object(d, num);
    u32 id     = field_number(d, widget, num);
    Obj v = field_value(d, id, (Obj){0}), look = field_look(d, widget, num);
    if (is_button(d, id)) {
        Obj n = pdf_get(d, pdf_get(d, widget, "AP"), "N");
        char z[128];
        snprintf(z, sizeof z, STR_FMT, STR_ARG(str_sub(obj_str(v), 0, 127)));
        widget = with(d, widget, "AS", obj_raw(n, z).kind == PO_NULL ? obj_name("Off") : v);
    } else if (look.kind == PO_STREAM) {
        Obj pair[] = {obj_name("N"), {.kind = PO_REF, .n = w->next}};
        put_object(w, w->next++, look);
        widget = with(d, widget, "AP", make_dict(d, pair, 1));
    }
    if (id == num)
        widget = with(d, widget, "V", v);
    put_object(w, num, widget);
}

/**
 * Write the changed fields and all their widgets.
 * @param w (Writer*)
 * @return (void)
 */
static void put_fields(Writer* w) {
    PdfFile* d = w->d;
    for (size_t i = 0; i + 1 < d->fields.n; i += 2) {
        u32 id    = (u32)d->fields.p[i].i;
        Obj field = pdf_object(d, id), kids = pdf_get(d, field, "Kids");
        if (kids.kind != PO_ARRAY) {
            put_widget(w, id);
            continue;
        }
        put_object(w, id, with(d, field, "V", d->fields.p[i + 1]));
        for (u32 k = 0; k < kids.n; k++)
            if (kids.v[k].kind == PO_REF && pdf_resolve(d, kids.v[k]).kind == PO_DICT)
                put_widget(w, kids.v[k].n);
    }
}

/**
 * Write a big-endian number of n bytes.
 * @param b (Buf*)
 * @param v (u64)
 * @param n (int)
 * @return (void)
 */
static void put_be(Buf* b, u64 v, int n) {
    while (n-- > 0)
        buf_putc(b, (char)(v >> (8 * n)));
}

/**
 * Write a cross-reference stream of all objects, so that sections of any kind need not be mixed.
 * @param w (Writer*)
 * @return (void)
 */
static void put_table(Writer* w) {
    PdfFile* d = w->d;
    u32 self = w->next++, n = 1;
    u64 at = w->out->n;
    vec_push(&w->added, (Added){self, at});
    u64* place = xcalloc(self + 1, sizeof *place);
    for (size_t i = 0; i < w->added.n; i++)
        place[w->added.p[i].num] = w->added.p[i].at;
    Buf t = {0};
    for (n = 0; n <= self; n++) {
        XEnt e  = n < d->nx ? d->x[n] : (XEnt){0};
        int how = place[n] ? 1 : e.type >= 2 ? e.type - 1 : 0;
        put_be(&t, (u64)how, 1);
        put_be(&t, place[n] ? place[n] : how ? e.at : 0, 6);
        put_be(&t, place[n] ? 0 : how ? e.gen : n ? 0 : 65535, 4);
    }
    buf_printf(w->out, "%u 0 obj\n<</Type/XRef/Size %u/W[1 6 4]/Length %zu", self, n, t.n);
    static const char* const keys[] = {"Root", "Info", "ID", "Encrypt"};
    for (size_t i = 0; i < ARRAY_LEN(keys); i++) {
        Obj o = obj_raw(d->trailer, keys[i]);
        if (o.kind == PO_NULL)
            continue;
        buf_printf(w->out, "/%s ", keys[i]);
        put_obj(w->out, o, 0, NULL, 0);
    }
    buf_puts(w->out, S(">>\nstream\n"));
    buf_puts(w->out, buf_str(&t));
    buf_printf(w->out, "\nendstream\nendobj\nstartxref\n%llu\n%%%%EOF\n", (unsigned long long)at);
    buf_free(&t);
    free(place);
}

/**
 * Write the file with the values of its fields; see pdfread.h.
 * @param d (PdfFile*)
 * @param out (Buf*)
 * @return (bool)
 */
bool pdf_save(PdfFile* d, Buf* out) {
    if (d->away)
        return d->away->save(d->there, out);
    buf_puts(out, pdf_bytes(d));
    if (!d->fields.n)
        return false;
    u32 top = d->nx;
    while (top > 1 && !d->x[top - 1].type)
        top--;
    Writer w = {.d = d, .out = out, .next = top};
    buf_putc(out, '\n');
    put_fields(&w);
    put_table(&w);
    vec_free(&w.added);
    if (w.failed) {
        out->n = 0;
        buf_puts(out, pdf_bytes(d));
    }
    return !w.failed;
}
