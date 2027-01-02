#include "wasm.h"
#include "os.h"
#include <stdarg.h>

enum {
    SEC_CUSTOM,
    SEC_TYPE,
    SEC_IMPORT,
    SEC_FUNCTION,
    SEC_TABLE,
    SEC_MEMORY,
    SEC_GLOBAL,
    SEC_EXPORT,
    SEC_START,
    SEC_ELEMENT,
    SEC_CODE,
    SEC_DATA,
    SEC_DATA_COUNT,
    SEC_TAG,
    SEC_LAST
};

#define WMAX_DEFS 1000000u
#define WMAX_BODY 7654321u
#define WMAX_NAME 100000u
#define MAX_LEB 5

/**
 * Leave the decoder with a message; the offset is where it stands.
 * @param d (WDec*)
 * @param fmt (const char*)
 * @return (void)
 */
_Noreturn void wdec_fail(WDec* d, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->err, sizeof d->err, fmt, ap);
    va_end(ap);
    d->err_at = (size_t)(d->p - d->base);
    longjmp(d->out, 1);
}

/**
 * Read one byte.
 * @param d (WDec*)
 * @return (u8)
 */
u8 wdec_u8(WDec* d) {
    if (d->p >= d->end)
        wdec_fail(d, "expected 1 byte");
    return *d->p++;
}

/**
 * Read a LEB128 number of at most `bits` bits; the unused bits of the last byte must be a sign or
 * zero extension.
 * @param d (WDec*)
 * @param bits (int)
 * @param is_signed (bool)
 * @return (u64)
 */
static u64 leb(WDec* d, int bits, bool is_signed) {
    u64 v     = 0;
    int shift = 0;
    for (;;) {
        u8 b = wdec_u8(d);
        v |= (u64)(b & 0x7F) << shift;
        int left = bits - shift;
        if (left < 7) {
            if (b & 0x80)
                wdec_fail(d, "invalid LEB128, length overflow");
            u8 rest = (u8)((b & 0x7F) >> (is_signed ? left - 1 : left));
            if (rest && !(is_signed && rest == 0x7F >> (left - 1)))
                wdec_fail(d, "invalid LEB128, extra bits in varint");
        }
        shift += 7;
        if (!(b & 0x80)) {
            if (is_signed && shift < 64 && b & 0x40)
                v |= ~0ull << shift;
            return v;
        }
        if (shift >= bits)
            wdec_fail(d, "invalid LEB128, length overflow");
    }
}

/**
 * Read an unsigned 32-bit number.
 * @param d (WDec*)
 * @return (u32)
 */
u32 wdec_u32(WDec* d) {
    if (LIKELY(d->p < d->end && *d->p < 0x80))
        return *d->p++;
    return (u32)leb(d, 32, false);
}

/**
 * Read a signed 32-bit number.
 * @param d (WDec*)
 * @return (i32)
 */
i32 wdec_i32(WDec* d) { return (i32)(u32)leb(d, 32, true); }

/**
 * Read a signed 64-bit number.
 * @param d (WDec*)
 * @return (i64)
 */
i64 wdec_i64(WDec* d) { return (i64)leb(d, 64, true); }

/**
 * Read an unsigned 64-bit number.
 * @param d (WDec*)
 * @return (u64)
 */
u64 wdec_u64(WDec* d) { return (u64)leb(d, 64, false); }

/**
 * Read a signed 33-bit number, as block types are.
 * @param d (WDec*)
 * @return (i64)
 */
i64 wdec_i33(WDec* d) { return (i64)leb(d, 33, true); }

/**
 * Take n bytes and return where they are.
 * @param d (WDec*)
 * @param n (size_t)
 * @return (const u8*)
 */
const u8* wdec_bytes(WDec* d, size_t n) {
    if ((size_t)(d->end - d->p) < n)
        wdec_fail(d, "expected %zu bytes, fell off end", n);
    const u8* p = d->p;
    d->p += n;
    return p;
}

/**
 * The name of a value type in messages.
 * @param t (u8)
 * @return (const char*)
 */
const char* wasm_type_name(u8 t) {
    switch (t) {
    case WT_I32:
        return "i32";
    case WT_I64:
        return "i64";
    case WT_F32:
        return "f32";
    case WT_F64:
        return "f64";
    case WT_V128:
        return "v128";
    case WT_FUNCREF:
        return "funcref";
    case WT_EXTERNREF:
        return "externref";
    case WT_EXNREF:
        return "exnref";
    default:
        return "<bot>";
    }
}

/**
 * Read a value type.
 * @param d (WDec*)
 * @return (u8)
 */
u8 wdec_valtype(WDec* d) {
    u8 t = wdec_u8(d);
    if (!(t >= WT_V128 && t <= WT_I32) && !wasm_is_ref(t))
        wdec_fail(d, "invalid value type 0x%x", t);
    return t;
}

/**
 * Read a reference type.
 * @param d (WDec*)
 * @return (u8)
 */
u8 wdec_reftype(WDec* d) {
    u8 t = wdec_valtype(d);
    if (!wasm_is_ref(t))
        wdec_fail(d, "expected a reference type, found %s", wasm_type_name(t));
    return t;
}

/**
 * The number of slots that n values take.
 * @param types (const u8*)
 * @param n (u32)
 * @return (u32)
 */
u32 wasm_slots(const u8* types, u32 n) {
    u32 s = 0;
    for (u32 i = 0; i < n; i++)
        s += wasm_width(types[i]);
    return s;
}

/**
 * Wait for the next n bytes when they are still coming, as far as there will be any.
 * @param d (WDec*)
 * @param n (size_t)
 * @return (void)
 */
static void await(WDec* d, size_t n) {
    size_t upto = MIN((size_t)(d->p - d->base) + n, d->limit);
    if (d->feed && upto > (size_t)(d->end - d->base))
        d->end = d->base + MIN(wasm_feed_wait(d->feed, upto), d->limit);
}

/**
 * Read an element count.
 * @param d (WDec*)
 * @param what (const char*)
 * @param max (u32)
 * @return (u32)
 */
static u32 count(WDec* d, const char* what, u32 max) {
    u32 n = wdec_u32(d);
    if (n > max)
        wdec_fail(d, "%s count of %u exceeds internal limit of %u", what, n, max);
    if (n > (size_t)(d->end - d->p))
        wdec_fail(d, "%s count of %u is more than the section can hold", what, n);
    return n;
}

/**
 * Is this well-formed UTF-8 without surrogates?
 * @param p (const u8*)
 * @param n (u32)
 * @return (bool)
 */
static bool valid_utf8(const u8* p, u32 n) {
    const u8* end = p + n;
    while (p < end) {
        u8 c = *p++;
        if (c < 0x80)
            continue;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
        if (c < 0xC2 || c > 0xF4 || end - p < more)
            return false;
        u8 lo = c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80;
        u8 hi = c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
        if (*p < lo || *p > hi)
            return false;
        for (p++; --more; p++)
            if (*p >> 6 != 2)
                return false;
    }
    return true;
}

/**
 * Read a name.
 * @param d (WDec*)
 * @return (Str)
 */
static Str name(WDec* d) {
    u32 n = wdec_u32(d);
    if (n > WMAX_NAME)
        wdec_fail(d, "name of %u bytes is too long", n);
    const u8* p = wdec_bytes(d, n);
    if (!valid_utf8(p, n))
        wdec_fail(d, "invalid UTF-8 string");
    return str_n((const char*)p, n);
}

/**
 * Make room for `more` elements after the n first ones of an arena array, which may move.
 * @param d (WDec*)
 * @param kind (int)
 * @param p (void*)
 * @param n (u32)
 * @param more (u32)
 * @param size (size_t)
 * @return (void*)
 */
static void* grow(WDec* d, int kind, void* p, u32 n, u32 more, size_t size) {
    if (n + more <= d->cap[kind])
        return p;
    u32 cap      = MAX(n + more, d->cap[kind] * 2);
    void* q      = arena_alloc(&d->m->arena, cap * size);
    d->cap[kind] = cap;
    if (n)
        memcpy(q, p, n * size);
    return q;
}

/**
 * Read the type section.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_types(WDec* d) {
    WModule* m = d->m;
    u32 n      = count(d, "types", WMAX_DEFS);
    m->types   = arena_array(&m->arena, WSig, n);
    for (u32 i = 0; i < n; i++) {
        u8 form = wdec_u8(d);
        if (form != 0x60)
            wdec_fail(d, "unknown type form: %d, expected 0x60", form);
        WSig* s   = &m->types[i];
        u32 np    = count(d, "param", WMAX_ARITY);
        s->params = d->p;
        for (u32 k = 0; k < np; k++)
            wdec_valtype(d);
        u32 nr     = count(d, "return", WMAX_ARITY);
        s->results = d->p;
        for (u32 k = 0; k < nr; k++)
            wdec_valtype(d);
        s->np     = (u16)np;
        s->nr     = (u16)nr;
        s->pslots = (u16)wasm_slots(s->params, np);
        s->rslots = (u16)wasm_slots(s->results, nr);
        Buf key   = {0};
        buf_puts(&key, S("wasm:"));
        buf_put(&key, s->params, np);
        buf_putc(&key, '>');
        buf_put(&key, s->results, nr);
        s->canon = atom(buf_str(&key));
        buf_free(&key);
        m->ntypes = i + 1;
    }
}

/**
 * Read a type index.
 * @param d (WDec*)
 * @return (WSig*)
 */
static WSig* type_index(WDec* d) {
    u32 i = wdec_u32(d);
    if (i >= d->m->ntypes)
        wdec_fail(d, "no signature at index %u (%u types)", i, d->m->ntypes);
    return &d->m->types[i];
}

/**
 * Read limits of a table or memory. Those of a 64-bit memory may be larger than what can be made.
 * @param d (WDec*)
 * @param what (const char*)
 * @param cap (u64)
 * @return (WLimits)
 */
static WLimits limits(WDec* d, const char* what, u64 cap) {
    u8 flags    = wdec_u8(d);
    bool memory = *what == 'm';
    bool is64   = memory && (flags & 4);
    if (is64)
        flags &= 3;
    bool shared = memory && flags == 3;
    if (flags == 2 && memory)
        wdec_fail(d, "shared memory must have a maximum defined");
    if (flags > 1 && !shared)
        wdec_fail(d, "invalid %s limits flags 0x%x", what, flags);
    WLimits l = {.has_max = flags & 1, .shared = shared, .is64 = is64};
    l.min     = is64 ? wdec_u64(d) : wdec_u32(d);
    if (l.min > (is64 ? WMAX_PAGES64 : cap))
        wdec_fail(d, "initial %s size (%llu) is larger than implementation limit (%llu)", what,
                  (unsigned long long)l.min, (unsigned long long)(is64 ? WMAX_PAGES64 : cap));
    l.max = !l.has_max ? UINT32_MAX : is64 ? wdec_u64(d) : wdec_u32(d);
    if (l.has_max && l.max < l.min)
        wdec_fail(d, "maximum %s size (%llu) is lower than the initial (%llu)", what,
                  (unsigned long long)l.max, (unsigned long long)l.min);
    return l;
}

/**
 * Read the limits of a memory.
 * @param d (WDec*)
 * @return (WLimits)
 */
static WLimits memory_type(WDec* d) {
    WLimits l = limits(d, "memory", WMAX_PAGES);
    u64 most  = l.is64 ? WMAX_PAGES64 : WMAX_PAGES;
    if (l.has_max && l.max > most)
        wdec_fail(d, "maximum memory size (%llu pages) is larger than implementation limit (%llu)",
                  (unsigned long long)l.max, (unsigned long long)most);
    return l;
}

/**
 * Read the type of a global.
 * @param d (WDec*)
 * @return (WGlobalType)
 */
static WGlobalType global_type(WDec* d) {
    u8 t   = wdec_valtype(d);
    u8 mut = wdec_u8(d);
    if (mut > 1)
        wdec_fail(d, "invalid mutability bit: 0x%x", mut);
    return (WGlobalType){t, mut};
}

/**
 * Read the type of a tag; it returns nothing.
 * @param d (WDec*)
 * @return (WSig*)
 */
static WSig* tag_type(WDec* d) {
    if (wdec_u8(d))
        wdec_fail(d, "exception attribute must be 0");
    WSig* s = type_index(d);
    if (s->nr)
        wdec_fail(d, "tag signature has non-void return");
    return s;
}

/**
 * Append a table, memory, global or tag to its index space.
 * @param d (WDec*)
 * @param kind (u8)
 * @return (u32)
 */
static u32 read_def(WDec* d, u8 kind) {
    WModule* m = d->m;
    switch (kind) {
    case WK_FUNC: {
        WSig* s             = type_index(d);
        m->funcs            = grow(d, kind, m->funcs, m->nfuncs, 1, sizeof *m->funcs);
        m->funcs[m->nfuncs] = s;
        return m->nfuncs++;
    }
    case WK_TABLE: {
        if (m->ntables >= 0xFFFF)
            wdec_fail(d, "too many tables");
        WTableType t          = {.type = wdec_reftype(d)};
        t.lim                 = limits(d, "table", WMAX_TABLE);
        m->tables             = grow(d, kind, m->tables, m->ntables, 1, sizeof *m->tables);
        m->tables[m->ntables] = t;
        return m->ntables++;
    }
    case WK_MEMORY: {
        if (m->nmems >= WMAX_MEMORIES)
            wdec_fail(d, "too many memories");
        WLimits l         = memory_type(d);
        m->mems           = grow(d, kind, m->mems, m->nmems, 1, sizeof *m->mems);
        m->mems[m->nmems] = l;
        return m->nmems++;
    }
    case WK_GLOBAL: {
        WGlobalType t             = global_type(d);
        m->globals                = grow(d, kind, m->globals, m->nglobals, 1, sizeof *m->globals);
        m->globals[m->nglobals].t = t;
        return m->nglobals++;
    }
    case WK_TAG: {
        WSig* s           = tag_type(d);
        m->tags           = grow(d, kind, m->tags, m->ntags, 1, sizeof *m->tags);
        m->tags[m->ntags] = s;
        return m->ntags++;
    }
    default:
        wdec_fail(d, "unknown import desc code 0x%02x", kind);
    }
}

/**
 * Read the import section.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_imports(WDec* d) {
    WModule* m = d->m;
    u32 n      = count(d, "imports", WMAX_DEFS);
    m->imports = arena_array(&m->arena, WImport, n);
    for (u32 i = 0; i < n; i++) {
        WImport* im = &m->imports[i];
        im->module  = name(d);
        im->name    = name(d);
        im->kind    = wdec_u8(d);
        im->index   = read_def(d, im->kind);
        m->nimports = i + 1;
    }
    m->ifuncs   = m->nfuncs;
    m->itables  = m->ntables;
    m->imems    = m->nmems;
    m->iglobals = m->nglobals;
    m->itags    = m->ntags;
}

/**
 * Pop the operands of a constant addition, subtraction or multiplication and compute it.
 * @param op (u8)
 * @param a (WSlot*)
 * @param b (u64)
 * @return (void)
 */
static void const_arith(u8 op, WSlot* a, u64 b) {
    static const char kinds[] = "+-*";
    bool is64                 = op >= 0x7C;
    char k                    = kinds[op - (is64 ? 0x7C : 0x6A)];
    u64 r                     = k == '+' ? a->u + b : k == '-' ? a->u - b : a->u * b;
    a->u                      = is64 ? r : (u32)r;
}

typedef struct WConst {
    u8 type;
    WSlot v[2];
} WConst;

/**
 * Read the global of a global.get in a constant expression.
 * @param d (WDec*)
 * @param inst (WInst*)
 * @return (WConst)
 */
static WConst const_global(WDec* d, WInst* inst) {
    u32 i = wdec_u32(d);
    if (i >= d->m->nglobals)
        wdec_fail(d, "Invalid global index: %u", i);
    if (d->m->globals[i].t.mut)
        wdec_fail(d, "mutable globals cannot be used in constant expressions");
    WConst c = {.type = d->m->globals[i].t.type};
    if (inst)
        memcpy(c.v, inst->globals[i]->v, sizeof c.v);
    return c;
}

/**
 * Read an instruction of a constant expression that pushes a value.
 * @param d (WDec*)
 * @param inst (WInst*)
 * @param op (u8)
 * @return (WConst)
 */
static WConst const_push(WDec* d, WInst* inst, u8 op) {
    WConst c = {0};
    switch (op) {
    case 0x23:
        return const_global(d, inst);
    case 0x41:
        c.type   = WT_I32;
        c.v[0].u = (u32)wdec_i32(d);
        return c;
    case 0x42:
        c.type   = WT_I64;
        c.v[0].s = wdec_i64(d);
        return c;
    case 0x43:
        c.type = WT_F32;
        memcpy(c.v, wdec_bytes(d, 4), 4);
        return c;
    case 0x44:
        c.type = WT_F64;
        memcpy(c.v, wdec_bytes(d, 8), 8);
        return c;
    case 0xD0:
        c.type   = wdec_reftype(d);
        c.v[0].u = JS_NULL;
        return c;
    case 0xD2: {
        u32 i = wdec_u32(d);
        if (i >= d->m->nfuncs)
            wdec_fail(d, "function index #%u is out of bounds", i);
        c.type = WT_FUNCREF;
        if (inst)
            c.v[0].u = wasm_func_obj(inst->cx, &inst->funcs[i]);
        else
            d->declared[i] = 1;
        return c;
    }
    case 0xFD:
        if (wdec_u32(d) == 12) {
            c.type = WT_V128;
            memcpy(c.v, wdec_bytes(d, 16), 16);
            return c;
        }
        break;
    default:
        break;
    }
    wdec_fail(d, "opcode 0x%02x is not allowed in constant expressions", op);
}

/**
 * Check a constant expression up to its end, and compute it when inst is given.
 * @param d (WDec*)
 * @param inst (WInst*)
 * @param want (u8)
 * @param out (WSlot[2])
 * @return (void)
 */
void wasm_const_expr(WDec* d, WInst* inst, u8 want, WSlot out[2]) {
    enum { DEPTH = 64 };

    WConst st[DEPTH];
    u32 n = 0;
    for (;;) {
        u8 op = wdec_u8(d);
        if (op == 0x0B)
            break;
        bool arith = (op >= 0x6A && op <= 0x6C) || (op >= 0x7C && op <= 0x7E);
        if (arith) {
            u8 t = op >= 0x7C ? WT_I64 : WT_I32;
            if (n < 2 || st[n - 1].type != t || st[n - 2].type != t)
                wdec_fail(d, "type error in constant expression");
            n--;
            const_arith(op, &st[n - 1].v[0], st[n].v[0].u);
            continue;
        }
        if (n == DEPTH)
            wdec_fail(d, "constant expression is too deep");
        st[n++] = const_push(d, inst, op);
    }
    if (n != 1 || st[0].type != want)
        wdec_fail(d, "type error in constant expression[0] (expected %s, got %s)",
                  wasm_type_name(want), n ? wasm_type_name(st[n - 1].type) : "nothing");
    memcpy(out, st[0].v, sizeof st[0].v);
}

/**
 * Check a constant expression and return its bytes.
 * @param d (WDec*)
 * @param want (u8)
 * @return (Str)
 */
static Str const_range(WDec* d, u8 want) {
    WSlot v[2];
    const u8* p = d->p;
    wasm_const_expr(d, NULL, want, v);
    return str_n((const char*)p, (size_t)(d->p - p));
}

/**
 * Read the table section; a table may have an initializer for its elements.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_tables(WDec* d) {
    u32 n = count(d, "table", 0xFFFF);
    for (u32 i = 0; i < n; i++) {
        bool init = d->p < d->end && *d->p == 0x40;
        if (init && (d->p++, wdec_u8(d)))
            wdec_fail(d, "invalid table definition");
        u32 at = read_def(d, WK_TABLE);
        if (init)
            d->m->tables[at].init = const_range(d, d->m->tables[at].type);
    }
}

/**
 * Read the global section.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_globals(WDec* d) {
    WModule* m = d->m;
    u32 n      = count(d, "globals", WMAX_DEFS);
    for (u32 i = 0; i < n; i++) {
        WGlobalDef g = {.t = global_type(d)};
        g.init       = const_range(d, g.t.type);
        m->globals   = grow(d, WK_GLOBAL, m->globals, m->nglobals, 1, sizeof *m->globals);
        m->globals[m->nglobals++] = g;
    }
}

/**
 * Read the export section.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_exports(WDec* d) {
    WModule* m = d->m;
    u32 n      = count(d, "exports", WMAX_DEFS);
    m->exports = arena_array(&m->arena, WExport, n);
    for (u32 i = 0; i < n; i++) {
        WExport* e       = &m->exports[i];
        const u32 lens[] = {m->nfuncs, m->ntables, m->nmems, m->nglobals, m->ntags};
        e->name          = name(d);
        e->kind          = wdec_u8(d);
        e->index         = wdec_u32(d);
        if (e->kind > WK_TAG || e->index >= lens[e->kind])
            wdec_fail(d, "export of kind %u: index %u is out of bounds", e->kind, e->index);
        if (map_has(&d->seen, e->name))
            wdec_fail(d, "Duplicate export name '%.*s'", (int)MIN(e->name.n, 80), e->name.p);
        map_set(&d->seen, e->name, m);
        if (e->kind == WK_FUNC)
            d->declared[e->index] = 1;
        m->nexports = i + 1;
        if (d->p >= d->end && i + 1 < n)
            wdec_fail(d, "expected %u more exports", n - i - 1);
    }
}

/**
 * Read a list of function indices or element expressions.
 * @param d (WDec*)
 * @param e (WElem*)
 * @param exprs (bool)
 * @return (void)
 */
static void elem_items(WDec* d, WElem* e, bool exprs) {
    e->n = count(d, "elements", WMAX_TABLE);
    if (exprs) {
        e->exprs = arena_array(&d->m->arena, Str, e->n);
        for (u32 i = 0; i < e->n; i++)
            e->exprs[i] = const_range(d, e->type);
        return;
    }
    e->funcs = arena_array(&d->m->arena, u32, e->n);
    for (u32 i = 0; i < e->n; i++) {
        e->funcs[i] = wdec_u32(d);
        if (e->funcs[i] >= d->m->nfuncs)
            wdec_fail(d, "function index #%u is out of bounds", e->funcs[i]);
        d->declared[e->funcs[i]] = 1;
    }
}

/**
 * Read the element section.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_elements(WDec* d) {
    WModule* m = d->m;
    u32 n      = count(d, "segment", WMAX_TABLE);
    m->elems   = arena_array(&m->arena, WElem, n);
    for (u32 i = 0; i < n; i++) {
        WElem* e  = &m->elems[i];
        u32 flags = wdec_u32(d);
        if (flags > 7)
            wdec_fail(d, "illegal flag value %u", flags);
        e->mode = !(flags & 1) ? WSEG_ACTIVE : flags & 2 ? WSEG_DECLARED : WSEG_PASSIVE;
        e->type = WT_FUNCREF;
        if (e->mode == WSEG_ACTIVE) {
            e->table = flags & 2 ? wdec_u32(d) : 0;
            if (e->table >= m->ntables)
                wdec_fail(d, "out of bounds table index %u", e->table);
            e->offset = const_range(d, WT_I32);
        }
        if (flags & 3) {
            if (flags & 4)
                e->type = wdec_reftype(d);
            else if (wdec_u8(d))
                wdec_fail(d, "illegal element kind, must be 0x00");
        }
        if (e->mode == WSEG_ACTIVE && e->type != m->tables[e->table].type)
            wdec_fail(d, "element segment of type %s is not a subtype of the table type %s",
                      wasm_type_name(e->type), wasm_type_name(m->tables[e->table].type));
        elem_items(d, e, flags & 4);
        m->nelems = i + 1;
    }
}

/**
 * Read the data section.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_data(WDec* d) {
    WModule* m = d->m;
    u32 n      = count(d, "data segments", WMAX_DEFS);
    if (d->has_dcount && n != d->data_count)
        wdec_fail(d, "data segments count %u mismatch (%u expected)", n, d->data_count);
    m->datas = arena_array(&m->arena, WData, n);
    for (u32 i = 0; i < n; i++) {
        WData* s  = &m->datas[i];
        u32 flags = wdec_u32(d);
        if (flags > 2)
            wdec_fail(d, "invalid data segment flag %u", flags);
        s->mode = flags & 1;
        if (!(flags & 1)) {
            s->mem = flags & 2 ? wdec_u32(d) : 0;
            if (s->mem >= m->nmems)
                wdec_fail(d, "invalid memory index for data segment (having %u memories)",
                          m->nmems);
            s->offset = const_range(d, m->mems[s->mem].is64 ? WT_I64 : WT_I32);
        }
        u32 len   = wdec_u32(d);
        s->bytes  = str_n((const char*)wdec_bytes(d, len), len);
        m->ndatas = i + 1;
    }
}

/**
 * Read the code section, which may still be coming: what is there is compiled meanwhile.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_code(WDec* d) {
    WModule* m = d->m;
    size_t all = d->limit - (size_t)(d->p - d->base);
    await(d, MAX_LEB);
    u32 n = wdec_u32(d);
    if (n != m->nfuncs - m->ifuncs)
        wdec_fail(d, "function body count %u mismatch (%u expected)", n, m->nfuncs - m->ifuncs);
    m->codes    = arena_array(&m->arena, WCode, n);
    Str* bodies = arena_array(&m->arena, Str, n);
    m->ncodes   = n;
    if (d->feed)
        wasm_team_start(d, bodies, n, all);
    for (u32 i = 0; i < n; i++) {
        await(d, MAX_LEB);
        u32 size = wdec_u32(d);
        if (size > WMAX_BODY)
            wdec_fail(d, "size %u > maximum function size %u", size, WMAX_BODY);
        await(d, size);
        bodies[i] = str_n((const char*)wdec_bytes(d, size), size);
        if (d->feed)
            wasm_team_ready(d->team, i + 1);
    }
    if (!d->feed) {
        wasm_team_start(d, bodies, n, all);
        wasm_team_ready(d->team, n);
    }
    wasm_team_finish(d);
    await(d, d->limit);
    if (d->end != d->base + d->limit)
        wdec_fail(d, "the section is cut short");
}

/**
 * Read the start section.
 * @param d (WDec*)
 * @return (void)
 */
static void sec_start(WDec* d) {
    WModule* m = d->m;
    m->start   = wdec_u32(d);
    if (m->start >= m->nfuncs)
        wdec_fail(d, "function index #%u is out of bounds", m->start);
    if (m->funcs[m->start]->np || m->funcs[m->start]->nr)
        wdec_fail(d, "invalid start function: non-zero parameter or return count");
    m->has_start = true;
}

/**
 * Read one section other than a custom one.
 * @param d (WDec*)
 * @param id (u8)
 * @return (void)
 */
static void section(WDec* d, u8 id) {
    WModule* m = d->m;
    switch (id) {
    case SEC_TYPE:
        sec_types(d);
        break;
    case SEC_IMPORT:
        sec_imports(d);
        break;
    case SEC_FUNCTION:
        for (u32 n = count(d, "functions", WMAX_DEFS); n; n--)
            read_def(d, WK_FUNC);
        break;
    case SEC_TABLE:
        sec_tables(d);
        break;
    case SEC_MEMORY:
        for (u32 n = count(d, "memory", WMAX_MEMORIES); n; n--)
            read_def(d, WK_MEMORY);
        break;
    case SEC_TAG:
        for (u32 n = count(d, "tag", WMAX_DEFS); n; n--)
            read_def(d, WK_TAG);
        break;
    case SEC_GLOBAL:
        sec_globals(d);
        break;
    case SEC_EXPORT:
        sec_exports(d);
        break;
    case SEC_START:
        sec_start(d);
        break;
    case SEC_ELEMENT:
        sec_elements(d);
        break;
    case SEC_DATA_COUNT:
        d->has_dcount = true;
        d->data_count = wdec_u32(d);
        break;
    case SEC_CODE:
        sec_code(d);
        break;
    default:
        sec_data(d);
        break;
    }
    if (d->p != d->end)
        wdec_fail(d, "section was shorter than expected size (%zu bytes left)",
                  (size_t)(d->end - d->p));
    if (id == SEC_FUNCTION || (id == SEC_IMPORT && m->nfuncs))
        d->declared = arena_alloc(&m->arena, m->nfuncs + 1);
}

/**
 * Append a custom section.
 * @param d (WDec*)
 * @return (void)
 */
static void custom(WDec* d) {
    WModule* m = d->m;

    enum { K_CUSTOM = WK_TAG + 1 };

    m->customs                = grow(d, K_CUSTOM, m->customs, m->ncustoms, 1, sizeof *m->customs);
    WCustom c                 = {.name = name(d)};
    c.bytes                   = str_n((const char*)d->p, (size_t)(d->end - d->p));
    m->customs[m->ncustoms++] = c;
    d->p                      = d->end;
}

/**
 * Read a whole module.
 * @param d (WDec*)
 * @return (void)
 */
static void read_module(WDec* d) {
    static const u8 order[SEC_LAST] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13, 11, 6};
    await(d, 8);
    const u8* magic = wdec_bytes(d, 4);
    if (memcmp(magic, "\0asm", 4)) {
        d->p = magic;
        wdec_fail(d, "expected magic word 00 61 73 6d, found %02x %02x %02x %02x", magic[0],
                  magic[1], magic[2], magic[3]);
    }
    if (d->end - d->p < 4 || memcmp(d->p, "\1\0\0\0", 4))
        wdec_fail(d, "expected version 01 00 00 00");
    d->p += 4;
    const size_t limit = d->limit;
    u8 last            = 0;
    d->declared        = arena_alloc(&d->m->arena, 1);
    for (;;) {
        await(d, 1 + MAX_LEB);
        if (d->p >= d->end)
            break;
        u8 id    = wdec_u8(d);
        u32 size = wdec_u32(d);
        if (id >= SEC_LAST)
            wdec_fail(d, "unknown section code #0x%02x", id);
        if (id && order[id] <= last)
            wdec_fail(d, "unexpected section with code %u", id);
        const u8* end = d->end;
        if (id != SEC_CODE || !d->feed) {
            await(d, size);
            end = d->end;
            wdec_bytes(d, size);
            d->p -= size;
        }
        d->limit = (size_t)(d->p - d->base) + size;
        d->end   = d->base + MIN(d->limit, (size_t)(end - d->base));
        if (id) {
            last = order[id];
            section(d, id);
        } else {
            custom(d);
        }
        d->end   = MAX(end, d->end);
        d->limit = limit;
    }
    if (d->m->nfuncs - d->m->ifuncs != d->m->ncodes)
        wdec_fail(d, "function count is %u, but code section is absent",
                  d->m->nfuncs - d->m->ifuncs);
    if (d->has_dcount && d->data_count != d->m->ndatas)
        wdec_fail(d, "data segments count 0 mismatch (%u expected)", d->data_count);
}

/**
 * Compile a module; NULL with a message in err when it is not valid.
 * @param feed (JSWasmFeed*) NULL, or where the bytes come from; it keeps them
 * @param p (u8*) malloced without a feed, and owned by the module
 * @param n (size_t)
 * @param err (char*)
 * @param errn (size_t)
 * @return (WModule*)
 */
static WModule* decode(JSWasmFeed* feed, u8* p, size_t n, char* err, size_t errn) {
    WDec* d = xcalloc(1, sizeof *d);
    d->feed = feed;
    d->m    = xcalloc(1, sizeof *d->m);
    atomic_store(&d->m->refs, 1);
    d->m->bytes = p;
    if (!setjmp(d->out)) {
        d->base = d->p = d->end = p;
        if (!feed && (!n || n > WMAX_MODULE))
            wdec_fail(d, n ? "module is too large" : "BufferSource argument is empty");
        d->end += n;
        d->limit = feed ? WMAX_MODULE : n;
        read_module(d);
        d->m->nbytes = (size_t)(d->end - d->base);
    } else {
        wasm_team_drop(d);
        char where[48] = "";
        if (d->in_body)
            snprintf(where, sizeof where, "Compiling function #%u failed: ", d->body);
        snprintf(err, errn, "%s%s @+%zu", where, d->err, d->err_at);
        if (feed)
            d->m->bytes = NULL;
        wasm_module_unref(d->m);
        d->m = NULL;
    }
    WModule* m = d->m;
    wasm_fn_free(d->fn);
    map_free(&d->seen);
    free(d);
    return m;
}

/**
 * Compile a module; NULL with a message in err when it is not valid.
 * @param p (const u8*)
 * @param n (size_t)
 * @param err (char*)
 * @param errn (size_t)
 * @return (WModule*)
 */
WModule* wasm_module_new(const u8* p, size_t n, char* err, size_t errn) {
    u8* copy = xmalloc(n + 1);
    if (n)
        memcpy(copy, p, n);
    return wasm_module_take(copy, n, err, errn);
}

/**
 * Compile a module from bytes that it owns from then on; NULL with a message in err when it is not
 * valid.
 * @param p (u8*) malloced
 * @param n (size_t)
 * @param err (char*)
 * @param errn (size_t)
 * @return (WModule*)
 */
WModule* wasm_module_take(u8* p, size_t n, char* err, size_t errn) {
    return decode(NULL, p, n, err, errn);
}

/**
 * Compile a module whose bytes are still coming.
 * @param f (JSWasmFeed*)
 * @param err (char*)
 * @param errn (size_t)
 * @return (WModule*)
 */
WModule* wasm_module_stream(JSWasmFeed* f, char* err, size_t errn) {
    u8* p      = wasm_feed_bytes(f);
    WModule* m = decode(f, p, 0, err, errn);
    bool whole = wasm_feed_whole(f);
    size_t n   = wasm_feed_wait(f, 0);
    if (m && whole && n <= WMAX_MODULE) {
        wasm_feed_give(f, m);
        return m;
    }
    if (m) {
        m->bytes = NULL;
        wasm_module_unref(m);
    }
    if (!whole) {
        *err = 0;
        return NULL;
    }
    return n > WMAX_MODULE ? wasm_module_take(NULL, n, err, errn)
                           : wasm_module_new(p, n, err, errn);
}

/**
 * Add a reference.
 * @param m (WModule*)
 * @return (void)
 */
void wasm_module_ref(WModule* m) { atomic_fetch_add(&m->refs, 1); }

/**
 * Drop a reference; the last one frees the module.
 * @param m (WModule*)
 * @return (void)
 */
void wasm_module_unref(WModule* m) {
    if (atomic_fetch_sub(&m->refs, 1) != 1)
        return;
    wasm_native_free(m);
    for (u32 i = 0; i < m->ncodes; i++) {
        free(m->codes[i].ins);
        free(m->codes[i].handlers);
    }
    arena_free(&m->arena);
    if (m->fed)
        os_mem_free(m->bytes, WMAX_MODULE);
    else
        free(m->bytes);
    free(m);
}
