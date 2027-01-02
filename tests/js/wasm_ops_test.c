#include "../../src/js/jit.h"
#include "../../src/js/wasm.h"
#include "js.h"
#include "wasm_mod.h"

enum { BY_SLOTS, BY_CONSTANT, BY_BRANCH };

typedef struct Op {
    u32 from, to;
    const char* in;
    char out;
} Op;

static const Op g_ops[] = {
    {0x45, 0x45, "i", 'i'},     {0x46, 0x4F, "ii", 'i'},    {0x50, 0x50, "l", 'i'},
    {0x51, 0x5A, "ll", 'i'},    {0x5B, 0x60, "ff", 'i'},    {0x61, 0x66, "dd", 'i'},
    {0x67, 0x69, "i", 'i'},     {0x6A, 0x78, "ii", 'i'},    {0x79, 0x7B, "l", 'l'},
    {0x7C, 0x8A, "ll", 'l'},    {0x8B, 0x91, "f", 'f'},     {0x92, 0x98, "ff", 'f'},
    {0x99, 0x9F, "d", 'd'},     {0xA0, 0xA6, "dd", 'd'},    {0xA7, 0xA7, "l", 'i'},
    {0xA8, 0xA9, "f", 'i'},     {0xAA, 0xAB, "d", 'i'},     {0xAC, 0xAD, "i", 'l'},
    {0xAE, 0xAF, "f", 'l'},     {0xB0, 0xB1, "d", 'l'},     {0xB2, 0xB3, "i", 'f'},
    {0xB4, 0xB5, "l", 'f'},     {0xB6, 0xB6, "d", 'f'},     {0xB7, 0xB8, "i", 'd'},
    {0xB9, 0xBA, "l", 'd'},     {0xBB, 0xBB, "f", 'd'},     {0xBC, 0xBC, "f", 'i'},
    {0xBD, 0xBD, "d", 'l'},     {0xBE, 0xBE, "i", 'f'},     {0xBF, 0xBF, "l", 'd'},
    {0xC0, 0xC1, "i", 'i'},     {0xC2, 0xC4, "l", 'l'},     {0xFC00, 0xFC01, "f", 'i'},
    {0xFC02, 0xFC03, "d", 'i'}, {0xFC04, 0xFC05, "f", 'l'}, {0xFC06, 0xFC07, "d", 'l'}};

static const i64 g_constants[] = {0, 1, -1, 2, 31, 32, 63, 64, 255, 32767, -32768};

static const char g_script[] =
    "(() => { const ints = [0n, 1n, -1n, 2n, 3n, 7n, -7n, 31n, 32n, 33n, 63n, 64n, 65n, 127n, "
    "128n, 255n, 32767n, 32768n, -32768n, 65535n, 65536n, 0x7fffffffn, 0x80000000n, 0xffffffffn, "
    "0x100000000n, 0x7fffffffffffffffn, -0x8000000000000000n, 0x123456789abcdefn]; const reals = "
    "[0, -0, 0.5, -0.5, 1, -1, -0.9, 1.5, 2.5, -2.5, 3.5, 2147483520, 2147483647, 2147483648, "
    "-2147483648, -2147483649, 4294967040, 4294967295, 4294967296, 9223371487098961920, "
    "9223372036854774784, 9223372036854775807, -9223372036854775808, 18446742974197923840, "
    "18446744073709549568, 18446744073709551615, 1e300, -1e300, 1e-310, 1e-45, Infinity, "
    "-Infinity, NaN]; const f = new Float32Array(1), fi = new Int32Array(f.buffer), d = new "
    "Float64Array(1), di = new BigInt64Array(d.buffer); const values = t => t == 'f' ? "
    "reals.map(v => { f[0] = v; return BigInt(fi[0]) }).concat([0x7fc00001n, -4194304n, "
    "0x7f800001n]) : t == 'd' ? reals.map(v => { d[0] = v; return di[0] "
    "}).concat([0x7ff8000000000001n, -2251799813685248n, 0x7ff0000000000001n]) : ints; const x = "
    "new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports; const out = []; for (const "
    "name in x) { let h = 0, n = 0; const types = name.split('_')[2]; const as = "
    "values(types[0]), bs = types.length > 1 && x[name].length > 1 ? values(types[1]) : [0n]; "
    "for (const a of as) for (const b of bs) { let r; try { r = String(x[name](a, b)) } catch (e) "
    "{ r = e.message } for (let i = 0; i < r.length; i++) h = h * 31 + r.charCodeAt(i) | 0; n++ } "
    "out.push(name + '=' + h + '/' + n) } return out.join(' ') })()";

/**
 * Append what makes a value of the type out of the i64 parameter.
 * @param b (Buf*)
 * @param t (char)
 * @param local (u32)
 * @return (void)
 */
static void argument(Buf* b, char t, u32 local) {
    buf_putc(b, 0x20);
    leb(b, local);
    if (t == 'i' || t == 'f')
        buf_putc(b, (char)0xA7);
    if (t == 'f' || t == 'd')
        buf_putc(b, (char)(t == 'f' ? 0xBE : 0xBF));
}

/**
 * Append an integer constant.
 * @param b (Buf*)
 * @param t (char)
 * @param v (i64)
 * @return (void)
 */
static void integer(Buf* b, char t, i64 v) {
    buf_putc(b, (char)(t == 'i' ? 0x41 : 0x42));
    for (;;) {
        u8 byte = v & 127;
        v >>= 7;
        bool last = (v == 0 && !(byte & 64)) || (v == -1 && byte & 64);
        buf_putc(b, (char)(last ? byte : byte | 128));
        if (last)
            return;
    }
}

/**
 * Add the function for one instruction in one form: (i64, i64) -> i64.
 * @param m (Mod*)
 * @param op (const Op*)
 * @param code (u32)
 * @param form (u32)
 * @param k (i64) the constant of BY_CONSTANT
 * @param number (u32) of the function
 * @return (void)
 */
static void function(Mod* m, const Op* op, u32 code, u32 form, i64 k, u32 number) {
    Buf b = {0};
    argument(&b, op->in[0], 0);
    if (op->in[1] && form == BY_CONSTANT)
        integer(&b, op->in[1], k);
    else if (op->in[1])
        argument(&b, op->in[1], 1);
    if (code >= 0xFC00)
        buf_putc(&b, (char)0xFC);
    buf_putc(&b, (char)code);
    if (form == BY_BRANCH)
        buf_puts(&b, S("\x04\x7f\x41\x01\x05\x41\x00\x0b"));
    if (op->out == 'f' && form != BY_BRANCH)
        buf_putc(&b, (char)0xBC);
    if (op->out == 'd')
        buf_putc(&b, (char)0xBD);
    if (op->out == 'i' || op->out == 'f')
        buf_putc(&b, (char)0xAD);
    char name[32];
    snprintf(name, sizeof name, "f%u_%x_%s", number, code, op->in);
    func(m, name, "ll:l", "", buf_str(&b));
    buf_free(&b);
}

/**
 * A module with every instruction on numbers, in the forms that are compiled differently.
 * @return (Str)
 */
static Str every_instruction(void) {
    Mod m = {0};
    u32 n = 0;
    for (size_t o = 0; o < ARRAY_LEN(g_ops); o++) {
        const Op* op = &g_ops[o];
        for (u32 code = op->from; code <= op->to; code++) {
            function(&m, op, code, BY_SLOTS, 0, n++);
            bool integers = op->in[1] && (op->in[1] == 'i' || op->in[1] == 'l');
            for (size_t k = 0; integers && k < ARRAY_LEN(g_constants); k++)
                function(&m, op, code, BY_CONSTANT, g_constants[k], n++);
            if (op->out == 'i' && code < 0x67)
                function(&m, op, code, BY_BRANCH, 0, n++);
        }
    }
    return finish(&m);
}

/**
 * What all the functions give for all values, with or without the compiler.
 * @param bytes (Str)
 * @param compiler (bool)
 * @param out (Arena*)
 * @return (Str)
 */
static Str answers(Str bytes, bool compiler, Arena* out) {
    JSRuntime* rt = js_runtime_new();
    JSContext* cx = js_context_new(rt);
    wasm_compiler = compiler;
    js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, bytes.p, bytes.n));
    u32 before = jit_mem_used();
    JSValue v  = js_eval(cx, str_c(g_script), S("t.js"), 1, 0);
    if (js_is_exception(v))
        v = js_take_exception(cx);
    Str s = js_to_str(cx, v, out);
#ifndef NO_JIT
    if (compiler && wasm_native_ready())
        CHECK(jit_mem_used() > before);
#endif
    js_context_free(cx);
    js_runtime_free(rt);
    return s;
}

/**
 * Stop the script after a while.
 * @param ud (void*)
 * @return (bool)
 */
static bool out_of_time(void* ud) { return --*(int*)ud < 0; }

/**
 * What compiled code must stop or must go through: tail calls, recursion, the edges of the memory,
 * exceptions and loops that never end.
 * @param compiler (bool)
 * @return (void)
 */
static void limits(bool compiler) {
    JSRuntime* rt = js_runtime_new();
    JSContext* cx = js_context_new(rt);
    wasm_compiler = compiler;
    Mod m         = {0};
    u32 none      = type(&m, ":");
    Buf tag       = {0};
    buf_putc(&tag, 0);
    leb(&tag, none);
    entry(&m, SEC_MEM, S("\1\1\4"));
    entry(&m, SEC_TAG, buf_str(&tag));
    entry(&m, SEC_TABLE, S("\x70\0\x01"));
    entry(&m, SEC_ELEM, S("\0\x41\0\x0b\x01\x01"));
    FUNC(&m, "down", "i:i", "", "\x20\0\x45\x04\x40\x41\x07\x0f\x0b\x20\0\x41\x01\x6b\x12\0");
    FUNC(&m, "indirect", "i:i", "",
         "\x20\0\x45\x04\x40\x41\x09\x0f\x0b\x20\0\x41\x01\x6b\x41\0\x13\x02\0");
    FUNC(&m, "deep", "i:i", "", "\x20\0\x10\x02\x41\x01\x6a");
    FUNC(&m, "load", "i:i", "", "\x20\0\x28\0\0");
    FUNC(&m, "far", "i:i", "", "\x20\0\x28\0\xff\xff\xff\xff\x0f");
    FUNC(&m, "grow", "i:i", "", "\x20\0\x40\0");
    FUNC(&m, "thrown", ":i", "", "\x02\x40\x1f\x40\x01\x02\0\x10\x07\x0b\x41\x01\x0f\x0b\x41\x02");
    FUNC(&m, "throws", ":", "", "\x08\0");
    FUNC(&m, "forever", ":", "", "\x03\x40\x1f\x40\x01\x02\0\x08\0\x0b\x0b");
    FUNC(&m, "spin", ":", "", "\x12\x09");
    Str b = finish(&m);
    buf_free(&tag);
    js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, b.p, b.n));
    JSValue v = js_eval(
        cx,
        S("var x = new WebAssembly.Instance(new WebAssembly.Module(bytes)).exports, t = f => { try "
          "{ return String(f()) } catch (e) { return e.constructor.name } }; [t(() => "
          "x.down(3e6)), "
          "t(() => x.indirect(0)), t(() => x.deep(1)), t(() => x.load(65532)), t(() => "
          "x.load(65533)), t(() => x.load(-1)), t(() => x.far(0)), t(() => x.far(-1)), t(() => "
          "x.grow(1)), t(() => x.load(131068)), t(() => x.load(131069)), t(() => x.grow(9)), t(() "
          "=> x.thrown())].join()"),
        S("t.js"), 1, 0);
    if (js_is_exception(v))
        v = js_take_exception(cx);
    CHECK_STR(js_to_str(cx, v, &ar),
              S("7,9,RangeError,0,RuntimeError,RuntimeError,RuntimeError,RuntimeError,1,0,"
                "RuntimeError,-1,2"));
    static const char* const endless[] = {"x.forever()", "x.spin()"};
    for (u32 k = 0; k < ARRAY_LEN(endless); k++) {
        int left = 100;
        js_set_interrupt(rt, out_of_time, &left);
        CHECK(js_is_exception(js_eval(cx, str_c(endless[k]), S("t.js"), 1, 0)) && js_stopped(cx));
        js_take_exception(cx);
        js_set_interrupt(rt, NULL, NULL);
    }
    js_context_free(cx);
    js_runtime_free(rt);
}

/**
 * Compiled code has to give what the interpreter gives.
 * @return (int)
 */
int main(void) {
    Arena out = {0};
    Str bytes = every_instruction();
    Str with = answers(bytes, true, &out), without = answers(bytes, false, &out);
    CHECK(str_find(with, S("=")) >= 0 && str_find(with, S("Error")) < 0);
    size_t at = 0;
    while (at < with.n && at < without.n && with.p[at] == without.p[at])
        at++;
    if (at < with.n || at < without.n) {
        size_t from = at > 40 ? at - 40 : 0;
        fprintf(stderr, "compiled ..." STR_FMT "\ninterpreted ..." STR_FMT "\n",
                STR_ARG(str_sub(with, from, MIN(with.n, at + 40))),
                STR_ARG(str_sub(without, from, MIN(without.n, at + 40))));
    }
    CHECK(str_eq(with, without));
    limits(true);
    limits(false);
    arena_free(&out);
    arena_free(&ar);
    TEST_DONE();
}
