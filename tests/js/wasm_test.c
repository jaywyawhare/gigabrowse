#include "wasm_mod.h"
#include "js.h"
#include <math.h>
#include <pthread.h>

static JSRuntime* rt;
static JSContext* cx;

/**
 * The value as a string, or "throws Name: message".
 * @param v (JSValue)
 * @return (Str)
 */
static Str show(JSValue v) {
    if (!js_is_exception(v))
        return js_to_str(cx, v, &ar);
    v     = js_take_exception(cx);
    Str s = js_to_str(cx, v, &ar);
    return arena_printf(&ar, "throws " STR_FMT, STR_ARG(s));
}

/**
 * Run a script.
 * @param src (const char*)
 * @return (JSValue)
 */
static JSValue ev(const char* src) { return js_eval(cx, str_c(src), S("t.js"), 1, 0); }

#define EV(src, want) CHECK_STR(show(ev(src)), S(want))

/**
 * Make the module's bytes the global `bytes` and its exports, if it needs no imports, `e`.
 * @param m (Mod*)
 * @return (void)
 */
static void load(Mod* m) {
    Str b = finish(m);
    js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, b.p, b.n));
    JSValue v =
        ev("try { e = new WebAssembly.Instance(new WebAssembly.Module(bytes), imp).exports; "
           "'ok'; } catch (x) { String(x) }");
    CHECK_STR(show(v), S("ok"));
}

/**
 * The message of compiling the module; "" when it is valid. validate() must say the same.
 * @param m (Mod*)
 * @return (Str)
 */
static Str compile_error(Mod* m) {
    Str b = finish(m);
    js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, b.p, b.n));
    Str r = show(ev("var r = ''; try { new WebAssembly.Module(bytes) } catch (x) { r = String(x) } "
                    "if (WebAssembly.validate(bytes) !== (r === '')) r = 'validate disagrees'; r"));
    ptrdiff_t at = str_find(r, S(" @+"));
    return at < 0 ? r : str_sub(r, 0, (size_t)at);
}

typedef struct OpCase {
    u8 op;
    const char* sig;
    const char* args;
    const char* want;
} OpCase;

static const OpCase g_ops[] = {
    {0x6A, "ii:i", "[2147483647,1],[-1,-1]", "-2147483648 -2"},
    {0x6B, "ii:i", "[-2147483648,1],[0,5]", "2147483647 -5"},
    {0x6C, "ii:i", "[65537,65537],[-1,-2147483648]", "131073 -2147483648"},
    {0x6D, "ii:i", "[-7,2],[-2147483648,-1],[1,0]",
     "-3 !divide result unrepresentable !divide by zero"},
    {0x6E, "ii:i", "[-1,2],[7,0],[-2147483648,-1]", "2147483647 !divide by zero 0"},
    {0x6F, "ii:i", "[-7,2],[-2147483648,-1],[1,0]", "-1 0 !remainder by zero"},
    {0x70, "ii:i", "[-1,10],[1,0]", "5 !remainder by zero"},
    {0x74, "ii:i", "[1,31],[1,32],[1,33],[3,-1]", "-2147483648 1 2 -2147483648"},
    {0x75, "ii:i", "[-8,1],[-8,33],[-1,31]", "-4 -4 -1"},
    {0x76, "ii:i", "[-8,1],[-1,31],[-1,32]", "2147483644 1 -1"},
    {0x77, "ii:i", "[-2147483647,1],[5,32],[5,0]", "3 5 5"},
    {0x78, "ii:i", "[3,1],[5,64]", "-2147483647 5"},
    {0x67, "i:i", "[0],[1],[-1]", "32 31 0"},
    {0x68, "i:i", "[0],[-2147483648],[8]", "32 31 3"},
    {0x69, "i:i", "[-1],[0],[255]", "32 0 8"},
    {0x48, "ii:i", "[-1,0],[0,-1]", "1 0"},
    {0x49, "ii:i", "[-1,0],[0,-1]", "0 1"},
    {0x7F, "ll:l", "[-9223372036854775808n,-1n],[7n,-2n],[1n,0n]",
     "!divide result unrepresentable -3 !divide by zero"},
    {0x80, "ll:l", "[-1n,2n],[1n,0n]", "9223372036854775807 !divide by zero"},
    {0x81, "ll:l", "[-9223372036854775808n,-1n],[-7n,2n],[1n,0n]", "0 -1 !remainder by zero"},
    {0x82, "ll:l", "[-1n,10n],[1n,0n]", "5 !remainder by zero"},
    {0x86, "ll:l", "[1n,63n],[1n,64n],[1n,65n]", "-9223372036854775808 1 2"},
    {0x87, "ll:l", "[-8n,65n]", "-4"},
    {0x88, "ll:l", "[-1n,63n]", "1"},
    {0x89, "ll:l", "[-9223372036854775807n,1n]", "3"},
    {0x79, "l:l", "[0n],[1n]", "64 63"},
    {0x92, "ff:f", "[0.1,0.2],[Infinity,-Infinity]", "0.30000001192092896 NaN"},
    {0x96, "ff:f", "[NaN,1],[1,NaN],[0,-0],[-1,1]", "NaN NaN -0 -1"},
    {0x97, "ff:f", "[NaN,1],[-0,0],[-1,1]", "NaN 0 1"},
    {0x90, "f:f", "[0.5],[1.5],[2.5],[-0.5],[NaN]", "0 2 2 -0 NaN"},
    {0xA4, "dd:d", "[NaN,1],[0,-0],[-Infinity,5]", "NaN -0 -Infinity"},
    {0xA5, "dd:d", "[1,NaN],[-0,0],[-Infinity,5]", "NaN 0 5"},
    {0xA6, "dd:d", "[1,-0],[-3,2]", "-1 3"},
    {0x9E, "d:d", "[0.5],[-1.5],[4503599627370497.5],[-0.2]", "0 -2 4503599627370498 -0"},
    {0x9F, "d:d", "[-1],[-0],[2]", "NaN -0 1.4142135623730951"},
    {0x9A, "d:d", "[0],[NaN]", "-0 NaN"},
    {0x63, "dd:i", "[NaN,1],[-1,0]", "0 1"},
    {0x62, "dd:i", "[NaN,NaN],[0,-0]", "1 0"},
    {0xAA, "d:i", "[2147483647.9],[2147483648],[-2147483648.9],[-2147483649],[NaN]",
     "2147483647 !float unrepresentable in integer range -2147483648 "
     "!float unrepresentable in integer range !float unrepresentable in integer range"},
    {0xAB, "d:i", "[-0.9],[4294967295.9],[4294967296],[-1]",
     "0 -1 !float unrepresentable in integer range !float unrepresentable in integer range"},
    {0xB0, "d:l", "[-9223372036854775808],[9223372036854775807]",
     "-9223372036854775808 !float unrepresentable in integer range"},
    {0xB1, "d:l", "[18446744073709549568],[18446744073709551616]",
     "-2048 !float unrepresentable in integer range"},
    {0xAC, "i:l", "[-1]", "-1"},
    {0xAD, "i:l", "[-1]", "4294967295"},
    {0xA7, "l:i", "[4294967297n],[2147483648n]", "1 -2147483648"},
    {0xB3, "i:f", "[-1],[16777217]", "4294967296 16777216"},
    {0xB5, "l:f", "[-1n]", "18446744073709552000"},
    {0xBC, "f:i", "[-0],[NaN]", "-2147483648 2143289344"},
    {0xC0, "i:i", "[128],[127],[-129]", "-128 127 127"},
    {0xC1, "i:i", "[32768]", "-32768"},
    {0xC4, "l:l", "[2147483648n]", "-2147483648"},
};

/**
 * Numeric instructions at their edges, with operands from locals and from constants.
 * @return (void)
 */
static void numbers(void) {
    Mod m = {0};
    char body[8], name[24];
    for (size_t i = 0; i < ARRAY_LEN(g_ops); i++) {
        size_t n = strchr(g_ops[i].sig, ':') - g_ops[i].sig, at = 0;
        for (size_t k = 0; k < n; k++) {
            body[at++] = 0x20;
            body[at++] = (char)k;
        }
        body[at++] = (char)g_ops[i].op;
        snprintf(name, sizeof name, "f%zu", i);
        func(&m, name, g_ops[i].sig, "", str_n(body, at));
    }
    load(&m);
    for (size_t i = 0; i < ARRAY_LEN(g_ops); i++) {
        Str src = arena_printf(
            &ar,
            "[%s].map(a => { try { const v = e.f%zu(...a); return Object.is(v, -0) ? '-0' : "
            "String(v) } catch (x) { return (x instanceof WebAssembly.RuntimeError ? '!' : '?') + "
            "x.message } }).join(' ')",
            g_ops[i].args, i);
        Str got = show(js_eval(cx, src, S("t.js"), 1, 0));
        if (!str_eq(got, str_c(g_ops[i].want)))
            fprintf(stderr, "opcode 0x%02x:\n", g_ops[i].op);
        CHECK_STR(got, str_c(g_ops[i].want));
    }
}

/**
 * Loads and stores: sign, unaligned addresses, the last bytes of memory, offsets beyond 2^32.
 * @return (void)
 */
static void memory(void) {
    Mod m = {0};
    entry(&m, SEC_MEM, S("\1\1\3"));
    export(&m, "m", 2, 0);
    FUNC(&m, "l32", "i:i", "", "\x20\0\x28\0\0");
    FUNC(&m, "l64", "i:l", "", "\x20\0\x29\0\0");
    FUNC(&m, "l8s", "i:i", "", "\x20\0\x2c\0\0");
    FUNC(&m, "l8u", "i:i", "", "\x20\0\x2d\0\0");
    FUNC(&m, "l16s", "i:l", "", "\x20\0\x32\0\0");
    FUNC(&m, "far", "i:i", "", "\x20\0\x28\0\xff\xff\xff\xff\x0f");
    FUNC(&m, "off", "i:i", "", "\x20\0\x2d\0\x80\x80\x04");
    FUNC(&m, "s32", "ii:", "", "\x20\0\x20\1\x36\0\0");
    FUNC(&m, "s64", "il:", "", "\x20\0\x20\1\x37\0\0");
    FUNC(&m, "s8", "ii:", "", "\x20\0\x20\1\x3a\0\0");
    FUNC(&m, "grow", "i:i", "", "\x20\0\x40\0");
    FUNC(&m, "size", ":i", "", "\x3f\0");
    FUNC(&m, "fill", "iii:", "", "\x20\0\x20\1\x20\2\xfc\x0b\0");
    FUNC(&m, "copy", "iii:", "", "\x20\0\x20\1\x20\2\xfc\x0a\0\0");
    load(&m);
    ev("var t = f => { try { return String(f()) } catch (x) { return x.message } }, u = new "
       "Uint8Array(e.m.buffer)");
    EV("e.s32(1, 0x80fe7f01); [e.l32(1), e.l8s(3), e.l8u(3), e.l8s(1), e.l16s(3), e.l64(1)].join()",
       "-2130804991,-2,254,1,-32514,2164162305");
    EV("[t(() => e.l32(65532)), t(() => e.l32(65533)), t(() => e.l32(-1)), t(() => e.l8u(65535)), "
       "t(() => e.l8u(65536)), t(() => e.l64(65528)), t(() => e.l64(65529))].join()",
       "0,memory access out of bounds,memory access out of bounds,0,memory access out of bounds,0,"
       "memory access out of bounds");
    EV("[t(() => e.far(0)), t(() => e.far(1)), t(() => e.far(5)), t(() => e.off(0)), t(() => "
       "e.off(-1))].join()",
       "memory access out of bounds,memory access out of bounds,memory access out of bounds,memory "
       "access out of bounds,memory access out of bounds");
    EV("[t(() => e.s32(65533, -1)), u[65533], t(() => e.s64(65528, -1n)), u[65535], t(() => "
       "e.s8(65536, 1))].join()",
       "memory access out of bounds,0,undefined,255,memory access out of bounds");
    EV("[t(() => e.fill(65530, 7, 6)), t(() => e.fill(65530, 9, 7)), u[65535], t(() => "
       "e.fill(65536, "
       "1, 0)), t(() => e.fill(65537, 1, 0)), t(() => e.copy(0, 65530, 7)), t(() => e.copy(-1, 0, "
       "2))].join()",
       "undefined,memory access out of bounds,7,undefined,memory access out of bounds,memory "
       "access "
       "out of bounds,memory access out of bounds");
    EV("u.set([1, 2, 3, 4], 0); e.copy(1, 0, 4); [...u.slice(0, 5)].join()", "1,1,2,3,4");
    EV("var b = e.m.buffer; [e.grow(1), b.byteLength, u.length, e.m.buffer.byteLength, e.size(), "
       "e.off(0), e.grow(2), e.size(), e.m.grow(1), t(() => e.m.grow(1)), e.size()].join()",
       "1,0,0,131072,2,0,-1,2,2,WebAssembly.Memory.grow(): Maximum memory size exceeded,3");
    EV("var r = new WebAssembly.Memory({initial: 1, maximum: 3}), old = r.buffer, b = "
       "r.toResizableBuffer(), u = new Uint8Array(b); b.resize(131072); r.grow(1); u[196607] = 9; "
       "[old.detached, b === r.buffer, b.maxByteLength, u.length, t(() => b.resize(65536)), t(() "
       "=> b.resize(196609)), r.toFixedLengthBuffer().byteLength, b.detached, new "
       "Uint8Array(r.buffer)[196607]].join()",
       "true,true,196608,196608,ArrayBuffer.prototype.resize: Invalid length "
       "parameter,ArrayBuffer.prototype.resize: Invalid length parameter,196608,true,9");
    EV("t(() => e.m.buffer.transfer())", "ArrayBuffer is not detachable and could not be cloned.");
    EV("var mem = new WebAssembly.Memory({initial: 1, maximum: 2, shared: true}), sb = mem.buffer; "
       "[sb.constructor.name, mem.grow(1), sb.byteLength, mem.buffer.byteLength].join()",
       "SharedArrayBuffer,1,65536,131072");
}

/**
 * Blocks, branches with values, locals that change while the stack still names them, calls.
 * @return (void)
 */
static void control(void) {
    Mod m = {0};
    FUNC(&m, "fib", "i:i", "",
         "\x20\0\x41\2\x48\4\x7f\x20\0\5\x20\0\x41\1\x6b\x10\0\x20\0\x41\2\x6b\x10\0\x6a\x0b");
    FUNC(&m, "sum", "i:i", "i",
         "\3\x40\x20\1\x20\0\x6a\x21\1\x20\0\x41\1\x6b\x22\0\x0d\0\x0b\x20\1");
    FUNC(&m, "table", "i:i", "",
         "\2\x7f\2\x7f\x41\7\x20\0\x0e\2\0\1\2\x0b\x41\1\x6a\x0b\x41\3\x6c");
    FUNC(&m, "alias", "i:i", "", "\x20\0\x20\0\x41\5\x21\0\x20\0\x6a\x6a");
    FUNC(&m, "swap", "ii:ii", "", "\x20\1\x20\0");
    FUNC(&m, "brif", "ii:i", "", "\x41\xe4\0\2\x7f\x41\3\x20\0\x20\1\x0d\0\x6a\x0b\x6a");
    FUNC(&m, "out", "ii:i", "", "\x20\0\x20\1\x20\1\x1b\x20\0\x0d\0\x41\x09\x6a");
    FUNC(&m, "deep", "i:i", "", "\x20\0\x10\7");
    FUNC(&m, "trap", ":", "", "\0");
    FUNC(&m, "tail", "i:i", "", "\x20\0\x45\4\x7f\x41\x2a\5\x20\0\x41\1\x6b\x12\x09\x0b");
    FUNC(&m, "forever", ":", "", "\3\x40\x0c\0\x0b");
    load(&m);
    EV("[e.fib(20), e.sum(100000), [0, 1, 2, 3, -1].map(e.table), e.alias(7), e.swap(1, 2)].join()",
       "6765,705082704,24,21,7,7,7,19,2,1");
    EV("[e.brif(5, 0), e.brif(5, 1), e.out(0, 6), e.out(3, 6), e.out(3, 0), e.tail(100000)].join()",
       "108,105,9,3,0,42");
    EV("e.deep(1)", "throws RangeError: Maximum call stack size exceeded");
    EV("e.trap()", "throws RuntimeError: unreachable");
    EV("[e.fib.name, e.fib.length, e.fib === e.fib, Object.isFrozen(e), String(e.fib)].join()",
       "0,1,true,true,function 0() { [native code] }");
}

/**
 * Imports, tables, globals, segments, exceptions between modules and script.
 * @return (void)
 */
static void linking(void) {
    Mod m = {0};
    import_func(&m, "f", "i:i");
    import_func(&m, "two", "lx:xl");
    buf_puts(&m.sec[SEC_IMPORT], S("\1m\1g\3\x7f\0"));
    m.n[SEC_IMPORT]++;
    entry(&m, SEC_TABLE, S("\x70\1\4\6"));
    entry(&m, SEC_TABLE, S("\x6f\0\2"));
    entry(&m, SEC_MEM, S("\0\1"));
    entry(&m, SEC_GLOBAL, S("\x7f\1\x23\0\x41\5\x6a\x0b"));
    entry(&m, SEC_ELEM, S("\0\x41\1\x0b\2\2\0"));
    entry(&m, SEC_ELEM, S("\1\0\1\2"));
    entry(&m, SEC_DATA, S("\0\x41\3\x0b\5hello"));
    entry(&m, SEC_DATA, S("\1\4pass"));
    buf_putc(&m.sec[SEC_DCOUNT], 2);
    m.n[SEC_DCOUNT] = 1;
    export(&m, "t", 1, 0);
    export(&m, "x", 1, 1);
    export(&m, "g", 3, 1);
    export(&m, "m", 2, 0);
    export(&m, "imported", 0, 0);
    FUNC(&m, "c", "i:i", "", "\x20\0\x10\0\x41\1\x6a");
    u32 t     = type(&m, "i:i");
    char ci[] = {0x20, 0, 0x20, 1, 0x11, (char)t, 0};
    func(&m, "ci", "ii:i", "", str_n(ci, sizeof ci));
    FUNC(&m, "pair", "lx:xl", "", "\x20\0\x20\1\x10\1");
    FUNC(&m, "init", "iii:", "", "\x20\0\x20\1\x20\2\xfc\x08\1\0");
    FUNC(&m, "drop", ":", "", "\xfc\x09\1");
    FUNC(&m, "tinit", "i:", "", "\x20\0\x41\0\x41\1\xfc\x0c\1\0");
    FUNC(&m, "null", ":i", "", "\xd0\x70\xd1");
    ev("var log = [], t = f => { try { return String(f()) } catch (x) { return x.name + ':' + "
       "x.message } }; imp = {m: {f: x => { log.push(x); if (x == 99) throw 'js'; return x * 2.7 "
       "}, two: (a, b) => [b, a], g: 37}}");
    load(&m);
    EV("[e.c(4), e.g.value, e.ci(4, 1), t(() => e.ci(4, 0)), t(() => e.ci(4, 9)), t(() => e.ci(1, "
       "2)), t(() => e.c(99)), log.join('/')].join()",
       "11,42,11,RuntimeError:function signature mismatch,RuntimeError:table index is out of "
       "bounds,2,undefined:undefined,4/4/1/99");
    EV("[e.t.get(1) === e.c, e.t.get(2) === e.imported, e.t.get(0), e.x.get(0), e.t.grow(2), t(() "
       "=> e.t.grow(1)), t(() => e.t.set(0, 5)), t(() => e.t.get(6))].join()",
       "true,true,,,4,RangeError:WebAssembly.Table.grow(): failed to grow table by 1,"
       "TypeError:WebAssembly.Table.set(): Argument 1 is invalid for table: function-typed object "
       "must be null (if nullable) or a Wasm function object,RangeError:WebAssembly.Table.get(): "
       "invalid address 6 in funcref table of size 6");
    EV("var q = {}; [e.pair(5n, q)[0] === q, e.pair(5n, q)[1], t(() => e.pair(5, q)), e.null()]"
       ".join()",
       "true,5,TypeError:Cannot convert 5 to a BigInt,1");
    EV("var u = new Uint8Array(e.m.buffer), s = () => String.fromCharCode(...u.slice(3, 8)); [s(), "
       "t(() => e.init(3, 0, 4)), s(), t(() => e.init(0, 1, 4)), t(() => e.drop()), t(() => "
       "e.init(0, 0, 1)), t(() => e.init(0, 0, 0)), t(() => e.tinit(3)), e.t.get(3) === "
       "e.c].join()",
       "hello,undefined,passo,RuntimeError:memory access out of "
       "bounds,undefined,RuntimeError:memory "
       "access out of bounds,undefined,undefined,true");
    EV("['{}', '{m: 1}', '{m: {}}', '{m: {f() {}}}', '{m: {f() {}, two() {}, g: 1n}}', '{m: {f: "
       "e.ci, two() {}, g: 1}}'].map(s => t(() => new WebAssembly.Instance(new "
       "WebAssembly.Module(bytes), eval('(' + s + ')')))).map(s => s.replace(/.*Import/, "
       "'')).join('|')",
       " #0 \"m\": module is not an object or function| #0 \"m\": module is not an object or "
       "function| #0 \"m\" \"f\": function import requires a callable| #1 \"m\" \"two\": function "
       "import requires a callable| #2 \"m\" \"g\": global import must be a number, valid Wasm "
       "reference, or WebAssembly.Global object| #0 \"m\" \"f\": imported function does not match "
       "the expected type");
    EV("JSON.stringify([WebAssembly.Module.imports(new WebAssembly.Module(bytes))[2], "
       "WebAssembly.Module.exports(new WebAssembly.Module(bytes))[3]])",
       "[{\"module\":\"m\",\"name\":\"g\",\"kind\":\"global\"},{\"name\":\"m\",\"kind\":\"memory\"}"
       "]");
}

/**
 * try_table with throw, and the older try/catch/rethrow/delegate.
 * @return (void)
 */
static void exceptions(void) {
    Mod m = {0};
    import_func(&m, "f", "i:i");
    u32 t = type(&m, "i:");
    Buf b = {0};
    buf_putc(&b, 0);
    leb(&b, t);
    entry(&m, SEC_TAG, buf_str(&b));
    buf_free(&b);
    export(&m, "tag", 4, 0);
    FUNC(&m, "thrower", "i:", "", "\x20\0\4\x40\x20\0\x08\0\x0b");
    FUNC(&m, "table", "i:i", "", "\2\x7f\x1f\x40\1\0\0\0\x20\0\x10\1\x0b\x41\x7f\x0f\x0b");
    FUNC(&m, "all", "i:i", "", "\2\x40\x1f\x40\1\2\0\x20\0\x10\0\x1a\x0b\x41\0\x0f\x0b\x41\1");
    FUNC(&m, "old", "i:i", "",
         "\6\x7f\x20\0\x10\1\x41\0\x07\0\x41\xe4\0\x6a\x19\x41\1\x0b\x41\x0a\x6a");
    FUNC(&m, "again", "i:i", "", "\6\x7f\x20\0\x10\1\x41\0\x07\0\x1a\x09\0\x0b");
    FUNC(&m, "delegate", "i:i", "", "\6\x7f\6\x7f\x20\0\x10\1\x41\0\x18\0\x07\0\x41\7\x6a\x0b");
    ev("imp = {m: {f: x => { if (x) throw x; return 0 }}}");
    load(&m);
    EV("[e.table(0), e.table(5), e.all(0), e.all(1), e.old(0), e.old(5), e.again(0), "
       "e.delegate(0), e.delegate(3)].join()",
       "-1,5,0,1,10,115,0,0,10");
    EV("var c = f => { try { f() } catch (x) { return x } }, x = c(() => e.again(8)); [x "
       "instanceof "
       "WebAssembly.Exception, x.is(e.tag), x.getArg(e.tag, 0), x instanceof Error].join()",
       "true,true,8,false");
    EV("var tag = new WebAssembly.Tag({parameters: ['i32', 'externref']}), y = new "
       "WebAssembly.Exception(tag, [7, 'q']); [y.is(tag), y.is(e.tag), y.getArg(tag, 1)].join()",
       "true,false,q");
    EV("var j = new WebAssembly.Instance(new WebAssembly.Module(new "
       "Uint8Array([0,97,115,109,1,0,0,0,1,12,3,96,1,111,0,96,0,0,96,0,1,111,2,14,2,1,109,1,106,4,"
       "0,0,1,109,1,102,0,1,3,3,2,2,0,7,9,2,1,103,0,1,1,104,0,2,10,25,2,16,0,2,111,31,64,1,0,0,0,"
       "16,0,11,208,111,11,11,6,0,32,0,8,0,11])), {m: {j: WebAssembly.JSTag, f() { throw log; "
       "}}}).exports; [j.g() === log, c(() => j.h(imp)) === imp, c(() => new "
       "WebAssembly.Exception(WebAssembly.JSTag, [1])).name].join()",
       "true,true,TypeError");
}

/**
 * Vectors: lanes, saturation, shuffles, and access at the end of memory.
 * @return (void)
 */
static void vectors(void) {
    Mod m = {0};
    entry(&m, SEC_MEM, S("\0\1"));
    export(&m, "m", 2, 0);
#define TWO(name, op)                                                                              \
    FUNC(&m, name, ":", "", "\x41\x20\x41\0\xfd\0\0\0\x41\x10\xfd\0\0\0\xfd" op "\xfd\x0b\0\0")
    TWO("add8", "\x6e");
    TWO("sat8", "\x6f");
    TWO("shuffle", "\x0d\0\x1f\1\x1e\2\x1d\3\x1c\0\0\0\0\x10\x10\x10\x10");
    TWO("swizzle", "\x0e");
    TWO("dot", "\xba\1");
    TWO("eq32", "\x37");
    TWO("addf", "\xe4\1");
#undef TWO
    FUNC(&m, "lane", ":i", "", "\x41\0\xfd\0\0\0\xfd\x15\x0f");
    FUNC(&m, "splat", "i:i", "v", "\x20\0\xfd\x0f\x22\1\x20\1\xfd\x6e\xfd\x1b\2");
    FUNC(&m, "load", "i:i", "", "\x20\0\xfd\0\0\0\xfd\x53");
    FUNC(&m, "store", "i:", "", "\x20\0\x41\1\xfd\x11\xfd\x0b\0\0");
    load(&m);
    ev("var u = new Uint8Array(e.m.buffer), out = f => { f(); return u.slice(32, 48).join(' ') }; "
       "for (let i = 0; i < 32; i++) u[i] = i * 9");
    EV("out(e.add8)", "144 162 180 198 216 234 252 14 32 50 68 86 104 122 140 158");
    EV("out(e.sat8)", "144 162 180 198 216 234 252 14 32 50 68 86 104 122 127 158");
    EV("out(e.shuffle)", "0 23 9 14 18 5 27 252 0 0 0 0 144 144 144 144");
    EV("u[16] = 3; u[17] = 16; out(e.swizzle)", "27 0 0 0 0 0 0 0 0 0 0 0 0 45 126 0");
    EV("out(e.eq32); u.copyWithin(16, 0, 4); out(e.eq32)",
       "255 255 255 255 0 0 0 0 0 0 0 0 0 0 0 0");
    EV("new Int16Array(e.m.buffer, 0, 16).fill(-32768); out(e.dot)",
       "0 0 0 128 0 0 0 128 0 0 0 128 0 0 0 128");
    EV("new Float32Array(e.m.buffer, 0, 8).set([1.5, NaN, Infinity, -0, 1, 1, -Infinity, -0]); "
       "e.addf(); [...new Float32Array(e.m.buffer, 32, 4)].map(x => Object.is(x, -0) ? '-0' : "
       "x).join()",
       "2.5,NaN,NaN,-0");
    EV("var t = f => { try { return String(f()) } catch (x) { return x.message } }; [e.lane(), "
       "e.splat(3), e.load(65520), t(() => e.load(65521)), t(() => e.load(-1)), t(() => "
       "e.store(65521)), u[65535]].join()",
       "-128,101058054,0,memory access out of bounds,memory access out of bounds,memory access out "
       "of bounds,0");
}

typedef struct Partner {
    JSCloned* memory;
    Str bytes;
    int sum;
} Partner;

/**
 * Another thread with an instance over the same memory: count together, grow, and wake the first.
 * @param ud (void*)
 * @return (void*)
 */
static void* partner(void* ud) {
    Partner* p       = ud;
    JSRuntime* other = js_runtime_new();
    JSContext* there = js_context_new(other);
    js_set(there, js_global(there), S("mem"), js_clone_read(there, p->memory, NULL));
    js_set(there, js_global(there), S("bytes"), js_arraybuffer(there, p->bytes.p, p->bytes.n));
    JSValue v = js_eval(there,
                        S("const e = new WebAssembly.Instance(new WebAssembly.Module(bytes), {m: "
                          "{mem}}).exports; for (let i = 0; i < 200000; i++) e.add16(64, 1); "
                          "e.grow(1); e.store(72, 1); e.store(196604, 7); while "
                          "(!e.notify(72, 1)); e.size()"),
                        S("t.js"), 1, 0);
    p->sum    = js_is_exception(v) ? -1 : js_as_int(v);
    js_context_free(there);
    js_runtime_free(other);
    return NULL;
}

/**
 * Two threads at one memory: no sum is lost, and what one grows the other can use.
 * @param bytes (Str) of the module of atomics()
 * @return (void)
 */
static void two_threads(Str bytes) {
    ev("mem = new WebAssembly.Memory({initial: 2, maximum: 4, shared: true}); e = new "
       "WebAssembly.Instance(new WebAssembly.Module(bytes), {m: {mem}}).exports");
    Partner p = {.memory = js_clone_write(cx, ev("mem"), NULL, 0, NULL), .bytes = bytes};
    pthread_t id;
    js_set_can_block(rt, true);
    CHECK(!pthread_create(&id, NULL, partner, &p));
    EV("for (let i = 0; i < 200000; i++) e.add16(64, 1); while (!e.load(72)); let woken = "
       "e.wait(72, 1, 20000000000n); [woken, e.load(64) & 65535, e.load(196604), "
       "e.size(), mem.buffer.byteLength].join()",
       "0,6784,7,3,196608");
    pthread_join(id, NULL);
    CHECK(p.sum == 3);
    js_set_can_block(rt, false);
    js_clone_free(p.memory);
}

/**
 * Shared memory: atomic access, growing, waiting, and linking with the right kind of memory.
 * @return (void)
 */
static void atomics(void) {
    Mod m = {0};
    buf_puts(&m.sec[SEC_IMPORT], S("\1m\3mem\2\3\1\4"));
    m.n[SEC_IMPORT]++;
#define ATOMIC(name, sig, args, op) FUNC(&m, name, sig, "", args "\xfe" op "\0")
    ATOMIC("load", "i:i", "\x20\0", "\x10\2");
    ATOMIC("load8", "i:l", "\x20\0", "\x14\0");
    ATOMIC("store", "ii:", "\x20\0\x20\1", "\x17\2");
    ATOMIC("add16", "ii:i", "\x20\0\x20\1", "\x21\1");
    ATOMIC("sub", "il:l", "\x20\0\x20\1", "\x26\3");
    ATOMIC("and", "ii:i", "\x20\0\x20\1", "\x2c\2");
    ATOMIC("xchg8", "ii:i", "\x20\0\x20\1", "\x43\0");
    ATOMIC("cas", "iii:i", "\x20\0\x20\1\x20\2", "\x48\2");
    ATOMIC("cas8", "iii:i", "\x20\0\x20\1\x20\2", "\x4a\0");
    ATOMIC("wait", "iil:i", "\x20\0\x20\1\x20\2", "\1\2");
    ATOMIC("notify", "ii:i", "\x20\0\x20\1", "\0\2");
#undef ATOMIC
    FUNC(&m, "grow", "i:i", "", "\x20\0\x40\0");
    FUNC(&m, "size", ":i", "", "\x3f\0");
    FUNC(&m, "last", ":i", "", "\x41\xfc\xff\7\x28\2\0\xfe\3\0");
    ev("var mem = new WebAssembly.Memory({initial: 1, maximum: 4, shared: true}), imp = {m: "
       "{mem}}, "
       "u = new Uint32Array(mem.buffer), t = f => { try { return String(f()) } catch (x) { return "
       "x.name + ': ' + x.message } }");
    load(&m);
    EV("e.store(0, -2); [e.load(0), e.load8(0), e.add16(0, 3), u[0], e.and(0, 0xff00ff), u[0], "
       "e.xchg8(1, 77), u[0] >>> 0].join()",
       "-2,254,65534,4294901761,-65535,16711681,0,16731393");
    EV("e.store(8, 5); e.store(12, 0); [e.sub(8, 7n), u[2] >>> 0, u[3] >>> 0, e.cas(8, 1, 2), "
       "u[2] >>> 0, e.cas(8, -2, 9), u[2], e.cas8(8, 0x109, 1), u[2], e.cas8(8, 9, 0x1ff), u[2]]"
       ".join()",
       "5,4294967294,4294967295,-2,4294967294,-2,9,9,9,9,255");
    EV("[t(() => e.load(2)), t(() => e.load(65536)), t(() => e.add16(1, 1)), t(() => e.load(-4))]"
       ".join()",
       "RuntimeError: operation does not support unaligned accesses,RuntimeError: memory access "
       "out of bounds,RuntimeError: operation does not support unaligned accesses,RuntimeError: "
       "memory access out of bounds");
    EV("[e.notify(0, 1), t(() => e.wait(0, 0, 0n)), t(() => e.last()), e.grow(1), e.size(), "
       "e.last(), mem.buffer.byteLength, e.grow(3), mem.grow(2), e.size()].join()",
       "0,RuntimeError: Atomics.wait cannot be called in this context,RuntimeError: memory access "
       "out of bounds,1,2,0,131072,-1,2,4");
    js_set_can_block(rt, true);
    EV("[e.wait(0, 1, 0n), e.wait(0, u[0], 1000n)].join()", "1,2");
    js_set_can_block(rt, false);
    EV("[{initial: 1, maximum: 4}, {initial: 1, maximum: 9, shared: true}].map(d => t(() => new "
       "WebAssembly.Instance(new WebAssembly.Module(bytes), {m: {mem: new "
       "WebAssembly.Memory(d)}}))).join()",
       "LinkError: WebAssembly.Instance(): Import #0 \"m\" \"mem\": mismatch in shared state of "
       "memory, declared = 1, imported = 0,LinkError: WebAssembly.Instance(): Import #0 \"m\" "
       "\"mem\": memory import has a larger maximum size 9 than the module's declared maximum 4");
    JSCloned* c      = js_clone_write(cx, ev("mem"), NULL, 0, NULL);
    JSRuntime* other = js_runtime_new();
    JSContext* there = js_context_new(other);
    js_set(there, js_global(there), S("mem"), js_clone_read(there, c, NULL));
    js_clone_free(c);
    JSValue r = js_eval(there,
                        S("const w = new Uint32Array(mem.buffer); w[5] = 55; "
                          "[mem.constructor.name, w.length, mem.buffer.constructor.name].join()"),
                        S("t.js"), 1, 0);
    CHECK_STR(js_to_str(there, r, &ar), S("Memory,65536,SharedArrayBuffer"));
    js_context_free(there);
    js_runtime_free(other);
    EV("e.load(20)", "55");
    u8* p;
    size_t n;
    JSArrayType type_;
    bool view;
    CHECK(js_buffer_bytes(js_get(cx, js_global(cx), S("bytes")), &p, &n, &type_, &view));
    two_threads(arena_str(&ar, str_n((const char*)p, n)));
}

/**
 * Compile a function body in a module with a memory and an i32 global that cannot change.
 * @param sig (const char*)
 * @param body (Str)
 * @return (Str)
 */
static Str body_error(const char* sig, Str body) {
    Mod m = {0};
    entry(&m, SEC_MEM, S("\0\1"));
    entry(&m, SEC_GLOBAL, S("\x7f\0\x41\0\x0b"));
    func(&m, "", sig, "", body);
    Str r = compile_error(&m);
    if (str_starts(r, S("CompileError: WebAssembly.Module(): Compiling function #0 failed: ")))
        return str_sub(r, 66, r.n);
    return r;
}

/**
 * Bodies and sections with one mistake each.
 * @return (void)
 */
static void malformed(void) {
#define BAD(sig, body, want) CHECK_STR(body_error(sig, S(body)), S(want))
    BAD("i:i", "\x20\0", "");
    BAD(":i", "", "expected 1 elements on the stack, found 0");
    BAD(":", "\x41\0", "expected 0 elements on the stack for fallthru, found 1");
    BAD("l:i", "\x20\0", "type error in branch[0] (expected i32, got i64)");
    BAD("il:i", "\x20\0\x20\1\x6a", "type error: expected type i32, found type i64");
    BAD(":i", "\x6a", "not enough arguments on the stack (need more, got 0)");
    BAD(":i", "\x41\1\2\x40\x6a\x0b", "not enough arguments on the stack (need more, got 0)");
    BAD(":", "\x0c\1", "invalid branch depth: 1");
    BAD(":", "\x20\0", "invalid local index: 0");
    BAD(":", "\x10\5", "function index #5 is out of bounds");
    BAD(":", "\x41\1\x24\0", "immutable global #0 cannot be assigned");
    BAD(":i", "\x41\0\x28\3\0",
        "invalid alignment; expected maximum alignment is 2, actual alignment is 3");
    BAD(":", "\xff", "invalid opcode 0xff");
    BAD(":", "\xfe\x4f\2\0", "invalid opcode 0xfe4f");
    BAD(":", "\xfe\x10\2\0", "expected 1 elements on the stack, found 0");
    BAD("i:i", "\x20\0\xfe\x10\1\0",
        "invalid alignment for atomic operation; expected alignment is 2, actual alignment is 1");
    BAD(":", "\xfb\0\0", "invalid opcode 0xfb");
    BAD(":", "\5", "else does not match an if");
    BAD(":i", "\x41\1\4\x7f\x41\1\x0b",
        "type error in fallthru: if without else needs equal parameters and results");
    BAD(":", "\xd2\0\x1a", "undeclared reference to function #0");
    BAD(":", "\x41\x80\x80\x80\x80\x80\0", "invalid LEB128, length overflow");
    BAD(":", "\x41\xff\xff\xff\xff\x0f\x1a", "invalid LEB128, extra bits in varint");
    BAD(":", "\xfc\x09\0", "data count section required");
    BAD(":", "\xfd\x80\2\x1a", "invalid simd opcode 0xfd100");
    BAD(":i", "\xfd\x0c\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\xfd\x15\x10", "invalid lane index");
    BAD(":", "\0\x6a\x1a\x20", "invalid local index: 11");
    BAD(":i", "\0\x6a", "");
    BAD(":i", "\0\x7c", "type error: expected type i32, found type i64");
    BAD(":i", "\2\x7f\0\x0b\x1a\0\x1b", "");
    BAD(":", "\2\x7c\2\x7d\0\x41\1\x0e\2\0\1\1\x0b\x1a\x44\0\0\0\0\0\0\0\0\x0b\x1a", "");
    BAD(":", "\2\x7c\0\x42\1\x41\1\x0e\1\0\0\x0b\x1a",
        "type error in branch[0] (expected f64, got i64)");
#undef BAD
    static const char* const heads[] = {"\0asm\2\0\0\0",
                                        "\0asm\1\0\0\0\1\1\0\1\1\0",
                                        "\0asm\1\0\0\0\3\1\0\1\1\0",
                                        "\0asm\1\0\0\0\1\5\0\0\0\0",
                                        "\0asm\1\0\0\0\5\4\1\2\1\2",
                                        "\0asm\1\0\0\0\5\3\1\x08\1\0"};
    static const u8 lens[]           = {8, 14, 14, 14, 14, 13};
    for (size_t i = 0; i < ARRAY_LEN(heads); i++) {
        js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, heads[i], lens[i]));
        EV("WebAssembly.validate(bytes)", "false");
    }
    EV("WebAssembly.validate(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0]))", "true");
    EV("try { WebAssembly.validate(1) } catch (x) { x.name }", "TypeError");
}

/**
 * A linear congruential generator: the runs are the same everywhere.
 * @param s (u32*)
 * @return (u32)
 */
static u32 next_random(u32* s) { return (*s = *s * 1664525 + 1013904223) >> 8; }

/**
 * Stop the script after a while.
 * @param ud (void*)
 * @return (bool)
 */
static bool out_of_time(void* ud) { return --*(int*)ud < 0; }

/**
 * Change a few bytes of a module at a time; whatever still compiles is run with odd arguments.
 * @param bytes (Str)
 * @param rounds (int)
 * @return (void)
 */
static void mutate(Str bytes, int rounds) {
    static int polls;
    u32 seed = 7;
    int ran  = 0;
    char* p  = malloc(bytes.n);
    js_set_interrupt(rt, out_of_time, &polls);
    for (int i = 0; i < rounds; i++) {
        memcpy(p, bytes.p, bytes.n);
        for (u32 k = 1 + next_random(&seed) % 3; k; k--) {
            u32 at = 8 + next_random(&seed) % (u32)(bytes.n - 8), how = next_random(&seed) % 4;
            p[at] = (char)(how == 0   ? next_random(&seed)
                           : how == 1 ? p[at] + 1
                           : how == 2 ? p[next_random(&seed) % bytes.n]
                                      : p[at] ^ 1 << next_random(&seed) % 8);
        }
        js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, p, bytes.n));
        polls     = 20;
        JSValue v = ev("(() => { let n = 0, x; try { x = new WebAssembly.Instance(new "
                       "WebAssembly.Module(bytes), fz) } catch (x) { return 0 } for (const k in "
                       "x.exports) for (const a of [[], [1, 2, 3], [-1, 65535, 65536], [1n, 2n, "
                       "3n], [NaN, 1e99, -7]]) try { n++; x.exports[k](...a) } catch (x) {} return "
                       "n })()");
        ran += js_is_exception(v) ? js_stopped(cx) : js_as_int(v) > 0;
        if (js_is_exception(v))
            js_take_exception(cx);
    }
    js_set_interrupt(rt, NULL, NULL);
    free(p);
    if (getenv("WASM_ROUNDS"))
        printf("%d of %d mutants ran\n", ran, rounds);
    CHECK(ran > 0);
}

/**
 * Mutate the module that load() left behind.
 * @param rounds (int)
 * @return (void)
 */
static void mutate_last(int rounds) {
    u8* p;
    size_t n;
    JSArrayType t;
    bool view;
    if (!js_buffer_bytes(js_get(cx, js_global(cx), S("bytes")), &p, &n, &t, &view))
        return;
    Str copy = arena_str(&ar, str_n((const char*)p, n));
    ev("fz = {m: {f: x => x, two: (a, b) => [b, a], g: 1}}");
    mutate(copy, rounds);
}

/**
 * An endless loop ends when the interrupt says so, and what the instance holds survives collection.
 * @return (void)
 */
static void runtime(void) {
    Mod m = {0};
    int n = 3;
    entry(&m, SEC_TABLE, S("\x6f\0\1"));
    export(&m, "t", 1, 0);
    import_func(&m, "f", "x:");
    FUNC(&m, "forever", ":", "", "\3\x40\x0c\0\x0b");
    FUNC(&m, "keep", "x:x", "x", "\x20\0\x21\1\xd0\x6f\x21\0\x20\1\x10\0\x20\1");
    ev("imp = {m: {f() { for (let i = 0; i < 1e5; i++) new Array(10) }}}");
    load(&m);
    js_set_interrupt(rt, out_of_time, &n);
    CHECK(js_is_exception(ev("e.forever()")) && js_stopped(cx));
    js_take_exception(cx);
    js_set_interrupt(rt, NULL, NULL);
    ev("e.t.set(0, {a: 'still here'}); imp = null");
    js_gc(rt);
    EV("e.t.get(0).a + e.keep({b: ' and here'}).b", "still here and here");
    ev("for (let i = 0; i < 300; i++) new WebAssembly.Memory({initial: 1})");
    ev("var p = ''; WebAssembly.instantiate(bytes, {m: {f() {}}}).then(r => p += Object.keys(r)"
       "); WebAssembly.compile(new Uint8Array(8)).catch(x => p += x.name)");
    js_run_jobs(rt);
    JSCloned* c      = js_clone_write(cx, ev("new WebAssembly.Module(bytes)"), NULL, 0, NULL);
    JSRuntime* other = js_runtime_new();
    JSContext* there = js_context_new(other);
    js_set(there, js_global(there), S("mod"), js_clone_read(there, c, NULL));
    js_clone_free(c);
    JSValue r =
        js_eval(there, S("new WebAssembly.Instance(mod, {m: {f() {}}}).exports.keep('cloned')"),
                S("t.js"), 1, 0);
    CHECK_STR(js_to_str(there, r, &ar), S("cloned"));
    js_context_free(there);
    js_runtime_free(other);
    js_gc(rt);
    EV("p", "CompileErrormodule,instance");
}

/**
 * Append "local n = n" or the sum of locals from `from` on.
 * @param b (Buf*)
 * @param from (u32)
 * @param n (u32)
 * @return (void)
 */
static void fill_and_sum(Buf* b, u32 from, u32 n) {
    for (u32 k = from; k < from + n; k++) {
        buf_puts(b, S("\x20\0\x21"));
        leb(b, k);
    }
    buf_puts(b, S("\x41\0"));
    for (u32 k = from; k < from + n; k++) {
        buf_putc(b, 0x20);
        leb(b, k);
        buf_putc(b, 0x6A);
    }
}

/**
 * What a hostile page may try: frames as large as can be at the end of the stack, functions that
 * take a compiler for ever, and all of the address space.
 * @return (void)
 */
static void hostile(void) {
    enum { WIDE = 49990, DEPTH = 15000, USED = 60, LOCALS = 2000, DEAD = 40000 };

    Mod m   = {0};
    Buf b   = {0};
    char* l = arena_alloc(&ar, WIDE + 1);
    memset(l, 'i', WIDE);
    l[WIDE] = 0;
    fill_and_sum(&b, WIDE + 1 - USED, USED);
    func(&m, "leaf", "i:i", l, buf_str(&b));
    b.n = 0;
    for (u32 k = 0; k < DEPTH; k++)
        buf_puts(&b, S("\x41\0"));
    buf_puts(&b, S("\x20\0\x10\0\x10\1\x0f"));
    func(&m, "deep", "i:i", l, buf_str(&b));
    b.n = 0;
    for (u32 k = 0; k < DEAD; k++)
        buf_puts(&b, S("\x20\0\x04\x40\0\x0b"));
    fill_and_sum(&b, 1, LOCALS);
    l[LOCALS] = 0;
    func(&m, "pieces", "i:i", l, buf_str(&b));
    ev("imp = {}");
    load(&m);
    EV("e.leaf(2)", "120");
    EV("for (let i = 0; i < 3; i++) try { e.deep(1) } catch (x) { p = x.name } p", "RangeError");
    EV("e.pieces(0)", "0");
    b.n = 0;
    for (u32 k = 0; k < 30000; k++)
        buf_puts(&b, S("\x06\x40\x20\0\x21\0\x19\x0b"));
    func(&m, "tries", "i:i", "", (buf_puts(&b, S("\x20\0")), buf_str(&b)));
    load(&m);
    EV("e.tries(5)", "5");
    buf_free(&b);
    EV("var held = []; try { for (;;) held.push(new WebAssembly.Memory({initial: 0})) } catch (x) "
       "{ p = x.name } [p, held.length > 100, held.length <= 1024].join()",
       "RangeError,true,true");
    EV("held = null; new WebAssembly.Memory({initial: 1}).buffer.byteLength", "65536");
}

/**
 * Calls of two bytes with 2000 operands: one function with too many of them, and a module whose
 * functions are small enough but have more machine code together than can be.
 * @return (void)
 */
static void wide_calls(void) {
    enum { WIDTH = 1000, PARTS = 14, CALLS = 1500, TOO_MANY = 10000 };

    Mod m = {0};
    Buf b = {0}, own = {0};
    char sig[2 * WIDTH + 2];
    memset(sig, 'i', sizeof sig);
    sig[WIDTH]         = ':';
    sig[2 * WIDTH + 1] = 0;
    for (u32 k = 0; k < WIDTH; k++) {
        buf_putc(&own, 0x20);
        leb(&own, k);
    }
    func(&m, "same", sig, "", buf_str(&own));
    for (u32 f = 0; f <= PARTS; f++) {
        char name[16];
        snprintf(name, sizeof name, "f%u", f);
        b.n = 0;
        buf_puts(&b, buf_str(&own));
        for (u32 k = 0; k < (f ? CALLS : TOO_MANY); k++)
            buf_puts(&b, S("\x10\0"));
        func(&m, name, sig, "", buf_str(&b));
    }
    ev("imp = {}");
    load(&m);
    EV("p = e.f1(...Array.from({length: 1000}, (_, i) => i)); [p.length, p[0], p[7], "
       "p[999]].join()",
       "1000,0,7,999");
    buf_free(&b);
    buf_free(&own);
}

/**
 * Run all parts; the mutation rounds are fewer than a fuzzing session needs: WASM_ROUNDS=n asks for
 * more.
 * @return (int)
 */
int main(void) {
    const char* more = getenv("WASM_ROUNDS");
    int rounds       = more ? atoi(more) : 400;
    rt               = js_runtime_new();
    cx               = js_context_new(rt);
    js_set_memory_limit(rt, (size_t)512 << 20);
    ev("var e, imp, bytes, fz");
    numbers();
    mutate_last(rounds);
    memory();
    mutate_last(rounds);
    control();
    mutate_last(rounds);
    linking();
    mutate_last(rounds);
    exceptions();
    mutate_last(rounds);
    vectors();
    mutate_last(rounds);
    atomics();
    malformed();
    runtime();
    hostile();
    wide_calls();
    js_context_free(cx);
    js_runtime_free(rt);
    arena_free(&ar);
    TEST_DONE();
}
