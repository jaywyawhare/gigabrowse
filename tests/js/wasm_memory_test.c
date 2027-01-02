#include "../../src/js/wasm.h"
#include "js.h"
#include "wasm_mod.h"

static JSRuntime* rt;
static JSContext* cx;

/**
 * Run a script and take its value as a string, or "throws Name".
 * @param src (const char*)
 * @return (Str)
 */
static Str ev(const char* src) {
    JSValue v = js_eval(cx, str_c(src), S("t.js"), 1, 0);
    if (!js_is_exception(v))
        return js_to_str(cx, v, &ar);
    v     = js_take_exception(cx);
    Str s = js_to_str(cx, v, &ar);
    return arena_printf(&ar, "throws " STR_FMT, STR_ARG(s));
}

#define EV(src, want) CHECK_STR(ev(src), S(want))

/**
 * Compile the module and make its exports the global `e`.
 * @param m (Mod*)
 * @return (void)
 */
static void load(Mod* m) {
    Str b = finish(m);
    js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, b.p, b.n));
    EV("try { e = new WebAssembly.Instance(new WebAssembly.Module(bytes), imp).exports; 'ok' } "
       "catch (x) { String(x) }",
       "ok");
}

/**
 * Whether the module is valid.
 * @param m (Mod*)
 * @return (bool)
 */
static bool valid(Mod* m) {
    Str b = finish(m);
    js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, b.p, b.n));
    return str_eq(ev("WebAssembly.validate(bytes)"), S("true"));
}

/**
 * Two memories: every kind of access goes to the one it names.
 * @return (void)
 */
static void two_memories(void) {
    Mod m = {0};
    entry(&m, SEC_MEM, S("\1\1\2"));
    entry(&m, SEC_MEM, S("\1\1\3"));
    export(&m, "a", 2, 0);
    export(&m, "b", 2, 1);
    FUNC(&m, "put", "ii:", "", "\x20\0\x20\1\x36\x42\x01\0");
    FUNC(&m, "get", "i:i", "", "\x20\0\x28\x42\x01\0");
    FUNC(&m, "get0", "i:i", "", "\x20\0\x28\x02\0");
    FUNC(&m, "get0named", "i:i", "", "\x20\0\x28\x42\x00\0");
    FUNC(&m, "low", "i:i", "", "\x20\0\x2c\x40\x01\0");
    FUNC(&m, "wide", "i:l", "", "\x20\0\x34\x42\x01\0");
    FUNC(&m, "far", "i:i", "", "\x20\0\x28\x42\x01\xff\xff\xff\xff\x0f");
    FUNC(&m, "size", ":i", "", "\x3f\x01");
    FUNC(&m, "grow", "i:i", "", "\x20\0\x40\x01");
    FUNC(&m, "fill", "iii:", "", "\x20\0\x20\1\x20\2\xfc\x0b\x01");
    FUNC(&m, "over", "iii:", "", "\x20\0\x20\1\x20\2\xfc\x0a\x00\x01");
    FUNC(&m, "init", "iii:", "", "\x20\0\x20\1\x20\2\xfc\x08\x01\x01");
    FUNC(&m, "vec", "ii:i", "",
         "\x20\0\x20\1\xfd\x11\xfd\x0b\x44\x01\0\x20\0\xfd\x00\x44\x01\0\xfd\x1b\x03");
    FUNC(&m, "add", "ii:i", "", "\x20\0\x20\1\xfe\x1e\x42\x01\0");
    entry(&m, SEC_DATA, S("\2\1\x41\x08\x0b\x02hi"));
    entry(&m, SEC_DATA, S("\1\5world"));
    buf_putc(&m.sec[SEC_DCOUNT], 2);
    m.n[SEC_DCOUNT] = 1;
    load(&m);
    EV("e.put(0, -2); [e.get(0), e.get0(0), e.get0named(0), e.low(0), e.wide(0)].join()",
       "-2,0,0,-2,-2");
    EV("new Uint8Array(e.b.buffer, 8, 2).join()", "104,105");
    EV("e.get(65532) + ',' + (() => { try { return e.get(65533) } catch (x) { return x.name } })()",
       "0,RuntimeError");
    EV("e.far(0)", "throws RuntimeError: memory access out of bounds");
    EV("[e.size(), e.grow(1), e.size(), e.grow(5), e.b.buffer.byteLength, "
       "e.a.buffer.byteLength].join()",
       "1,1,2,-1,131072,65536");
    EV("e.fill(100, 7, 4); e.over(0, 100, 4); new Uint8Array(e.a.buffer, 0, 5).join()",
       "7,7,7,7,0");
    EV("e.init(20, 0, 5); String.fromCharCode(...new Uint8Array(e.b.buffer, 20, 5))", "world");
    EV("e.fill(131071, 1, 2)", "throws RuntimeError: memory access out of bounds");
    EV("e.over(0, 131071, 2)", "throws RuntimeError: memory access out of bounds");
    EV("e.vec(64, 11)", "11");
    EV("e.add(0, 5) + ',' + e.get(0)", "-2,3");
    EV("e.add(2, 1)", "throws RuntimeError: operation does not support unaligned accesses");
}

/**
 * A 64-bit memory: BigInt addresses, offsets beyond 32 bits, and sums that wrap.
 * @return (void)
 */
static void memory64(void) {
    Mod m = {0};
    entry(&m, SEC_MEM, S("\5\1\4"));
    export(&m, "m", 2, 0);
    FUNC(&m, "put", "li:", "", "\x20\0\x20\1\x36\x02\0");
    FUNC(&m, "get", "l:i", "", "\x20\0\x28\x02\0");
    FUNC(&m, "big", "l:i", "", "\x20\0\x28\x02\x80\x80\x80\x80\x10");
    FUNC(&m, "wrap", "l:i", "", "\x20\0\x28\x02\xf8\xff\xff\xff\xff\xff\xff\xff\xff\x01");
    FUNC(&m, "size", ":l", "", "\x3f\x00");
    FUNC(&m, "grow", "l:l", "", "\x20\0\x40\x00");
    FUNC(&m, "fill", "lil:", "", "\x20\0\x20\1\x20\2\xfc\x0b\x00");
    FUNC(&m, "copy", "lll:", "", "\x20\0\x20\1\x20\2\xfc\x0a\x00\x00");
    FUNC(&m, "load8", "l:l", "", "\x20\0\x30\x00\0");
    entry(&m, SEC_DATA, S("\0\x42\x10\x0b\x02ok"));
    load(&m);
    EV("e.put(8n, 77); e.get(8n)", "77");
    EV("e.get(16n) & 65535", "27503");
    EV("e.get(65532n)", "0");
    EV("e.get(65533n)", "throws RuntimeError: memory access out of bounds");
    EV("e.get(4294967304n)", "throws RuntimeError: memory access out of bounds");
    EV("e.get(-1n)", "throws RuntimeError: memory access out of bounds");
    EV("e.big(8n)", "throws RuntimeError: memory access out of bounds");
    EV("e.wrap(16n)", "throws RuntimeError: memory access out of bounds");
    EV("e.wrap(8n)", "throws RuntimeError: memory access out of bounds");
    EV("[e.size(), e.grow(1n), e.size(), e.grow(100n), e.grow(-1n), e.grow(4294967297n)].join()",
       "1,1,2,-1,-1,-1");
    EV("e.fill(100n, 9, 3n); e.copy(200n, 100n, 3n); e.load8(202n)", "9");
    EV("e.fill(1n, 0, -1n)", "throws RuntimeError: memory access out of bounds");
    EV("e.copy(0n, -1n, 2n)", "throws RuntimeError: memory access out of bounds");
    EV("e.get(8)", "throws TypeError: Cannot convert 8 to a BigInt");
}

/**
 * The JavaScript side, linking, and what is refused.
 * @return (void)
 */
static void outside(void) {
    EV("var m = new WebAssembly.Memory({address: 'i64', initial: 1n, maximum: 3n}); "
       "[typeof m.grow(1n), m.grow(0n), m.buffer.byteLength].join()",
       "bigint,2,131072");
    EV("m.grow(1)", "throws TypeError: Cannot convert 1 to a BigInt");
    EV("new WebAssembly.Memory({address: 'i64', initial: 70000n}).buffer",
       "throws RangeError: WebAssembly.Memory(): could not allocate memory");
    EV("new WebAssembly.Memory({address: 'i16', initial: 1})",
       "throws TypeError: WebAssembly.Memory(): Property 'address' must be 'i32' or 'i64'");
    Mod mod = {0};
    entry(&mod, SEC_IMPORT, S("\1m\1m\2\0\1"));
    FUNC(&mod, "get", "i:i", "", "\x20\0\x28\x02\0");
    Str b = finish(&mod);
    js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, b.p, b.n));
    EV("try { new WebAssembly.Instance(new WebAssembly.Module(bytes), {m: {m}}) } catch (x) { "
       "x.name + ': ' + x.message }",
       "LinkError: WebAssembly.Instance(): Import #0 \"m\" \"m\": mismatch in address type of "
       "memory");

    static const struct {
        Str mem;
        const char* sig;
        Str body;
    } bad[] = {
        {S("\0\1"), "l:i", S("\x20\0\x28\x02\0")},
        {S("\4\1"), "i:i", S("\x20\0\x28\x02\0")},
        {S("\0\1"), "i:i", S("\x20\0\x28\x42\x01\0")},
        {S("\0\1"), "i:i", S("\x20\0\x28\x02\x80\x80\x80\x80\x10")},
        {S("\0\1"), "i:i", S("\x20\0\x28\x80\x01\0")},
        {S("\4\1"), ":i", S("\x3f\0")},
        {S("\0\1"), ":i", S("\x3f\1")},
    };

    for (size_t i = 0; i < ARRAY_LEN(bad); i++) {
        Mod x = {0};
        entry(&x, SEC_MEM, bad[i].mem);
        func(&x, "f", bad[i].sig, "", bad[i].body);
        CHECK(!valid(&x));
    }
}

/**
 * Change bytes of modules at random; what still compiles is run with awkward arguments.
 * @return (void)
 */
static void mutate(void) {
    Mod m = {0};
    entry(&m, SEC_MEM, S("\1\1\2"));
    entry(&m, SEC_MEM, S("\5\1\3"));
    FUNC(&m, "a", "il:i", "",
         "\x20\1\x20\0\x36\x42\x01\x08\x20\1\x28\x42\x01\x08\x20\0\x28\x02\0\x6a");
    FUNC(&m, "b", "il:i", "",
         "\x20\1\x20\1\x42\x04\xfc\x0a\x01\x01\x20\0\x20\1\x42\x02\xfc\x0a\x00\x01\x20\0\x40\0");
    FUNC(&m, "c", "il:i", "",
         "\x20\1\xfd\x00\x44\x01\0\xfd\x1b\x01\x20\1\x20\0\xfe\x1e\x42\x01\0\x6a");
    Str b  = finish(&m);
    u8* p  = arena_alloc(&ar, b.n);
    u64 rs = 0x9E3779B97F4A7C15u;
    ev("var run = () => { try { const x = new WebAssembly.Instance(new WebAssembly.Module(bytes))"
       ".exports; for (const f in x) if (typeof x[f] == 'function') for (const a of [0, -1, "
       "65533]) "
       "for (const l of [0n, -1n, 65533n, 4294967296n]) try { x[f](a, l) } catch (e) {} } catch "
       "(e) "
       "{} }");
    const char* more = getenv("WASM_ROUNDS");
    for (int round = more ? atoi(more) : 3000; round > 0; round--) {
        memcpy(p, b.p, b.n);
        for (u32 k = 1 + (u32)(rs % 3); k; k--) {
            rs ^= rs << 13;
            rs ^= rs >> 7;
            rs ^= rs << 17;
            p[8 + (rs >> 16) % (b.n - 8)] = (u8)(rs >> 40);
        }
        js_set(cx, js_global(cx), S("bytes"), js_arraybuffer(cx, (const char*)p, b.n));
        ev("run()");
    }
    CHECK(true);
}

/**
 * What every load and store gives through one way to reach a memory.
 * @param way (u32) 0: the first memory, 1: the second, 2: a 64-bit one
 * @return (Str)
 */
static Str every_access(u32 way) {
    static const char types[] = "ilfdiiiillllllilfdiilll";
    Mod m                     = {0};
    for (u32 k = 0; k <= way % 2; k++)
        entry(&m, SEC_MEM, way == 2 ? S("\4\1") : S("\0\1"));
    for (u32 op = 0x28; op <= 0x3E; op++) {
        char t     = types[op - 0x28];
        bool store = op >= 0x36;
        char at    = way == 2 ? 'l' : 'i';
        Buf b      = {0};
        char name[16], sig[8];
        buf_puts(&b, S("\x20\0"));
        if (store) {
            buf_puts(&b, S("\x20\1"));
            if (t == 'i')
                buf_putc(&b, (char)0xA7);
            if (t == 'f')
                buf_puts(&b, S("\xa7\xbe"));
            if (t == 'd')
                buf_putc(&b, (char)0xBF);
        }
        buf_putc(&b, (char)op);
        buf_puts(&b, way == 1 ? S("\x40\x01\x03") : S("\0\x03"));
        if (store) {
            buf_puts(&b, S("\x20\0\x29"));
            buf_puts(&b, way == 1 ? S("\x40\x01\x03") : S("\0\x03"));
        } else if (t == 'i') {
            buf_putc(&b, (char)0xAD);
        } else if (t == 'f') {
            buf_puts(&b, S("\xbc\xad"));
        } else if (t == 'd') {
            buf_putc(&b, (char)0xBD);
        }
        snprintf(name, sizeof name, "f%02x", op);
        snprintf(sig, sizeof sig, store ? "%cl:l" : "%c:l", at);
        func(&m, name, sig, "", buf_str(&b));
        buf_free(&b);
    }
    entry(&m, SEC_DATA,
          way == 1   ? S("\2\1\x41\0\x0b\x10\x81\x92\xa3\xb4\xc5\xd6\xe7\xf8\x09\x1a\x2b\x3c"
                         "\x4d\x5e\x6f\x70")
          : way == 2 ? S("\0\x42\0\x0b\x10\x81\x92\xa3\xb4\xc5\xd6\xe7\xf8\x09\x1a\x2b\x3c\x4d"
                         "\x5e\x6f\x70")
                     : S("\0\x41\0\x0b\x10\x81\x92\xa3\xb4\xc5\xd6\xe7\xf8\x09\x1a\x2b\x3c\x4d"
                         "\x5e\x6f\x70"));
    load(&m);
    js_set(cx, js_global(cx), S("wide"), js_int(way == 2));
    return ev("var out = []; for (const f in e) for (const a of [0, 1, 3, 5, 65525, 65534]) { "
              "const p = wide ? BigInt(a) : a; try { out.push(String(e[f](p, "
              "0x8091a2b3c4d5e6f7n))) } catch (x) { out.push(x.name) } } out.join()");
}

/**
 * Run all parts.
 * @return (int)
 */
int main(void) {
    rt = js_runtime_new();
    cx = js_context_new(rt);
    js_set_memory_limit(rt, (size_t)512 << 20);
    ev("var e, imp, bytes");
    two_memories();
    memory64();
    outside();
    Str first = every_access(0);
    CHECK(str_find(first, S("RuntimeError")) >= 0 && first.n > 1000);
    CHECK_STR(every_access(1), first);
    CHECK_STR(every_access(2), first);
    mutate();
    js_context_free(cx);
    js_runtime_free(rt);
    arena_free(&ar);
    TEST_DONE();
}
