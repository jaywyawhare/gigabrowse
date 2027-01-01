#include "wgsl.h"
#include "../test.h"

static const char everything[] =
    "enable f16;\n"
    "struct Light { pos: vec3f, power: f32, color: vec3<f32>, dir: vec3f }\n"
    "struct Scene { view: mat4x4f, proj: mat4x4<f32>, n: mat3x3f, lights: array<Light, 4>, co"
    "unt: u32, @size(32) x: f32, y: vec2f }\n"
    "@group(0) @binding(0) var<uniform> scene: Scene;\n"
    "@group(0) @binding(1) var<storage, read_write> data: array<vec3f>;\n"
    "struct Tail { n: atomic<u32>, items: array<vec4u> }\n"
    "@group(1) @binding(0) var<storage, read_write> tail: Tail;\n"
    "@group(1) @binding(1) var tex: texture_2d<f32>;\n"
    "@group(1) @binding(2) var smp: sampler;\n"
    "@group(1) @binding(3) var out: texture_storage_2d<rgba8unorm, write>;\n"
    "@group(1) @binding(4) var<storage, read> ro: array<u32>;\n"
    "@id(7) override scale: f32 = 2.0;\n"
    "override wg = 8u;\n"
    "const PI = acos(-1.0);\n"
    "const table = array(1.0, 2.0, 3.5);\n"
    "const m = mat2x2(1, 2, 3, 4);\n"
    "var<private> seed: u32 = 12u;\n"
    "var<workgroup> shared_: array<atomic<u32>, wg * 2>;\n"
    "var<workgroup> big: array<vec3f, 64>;\n"
    "alias V = vec4<f32>;\n"
    "fn rand() -> f32 { seed = seed * 1664525u + 1013904223u; return f32(seed) / 4294967296.0"
    "; }\n"
    "fn hash(p: vec2f) -> vec3f { var p3 = fract(vec3f(p.xyx) * vec3(.1031, .1030, .0973)); p"
    "3 += dot(p3, p3.yzx + 33.33); return fract((p3.xxy + p3.yzz) * p3.zyx); }\n"
    "fn bump(p: ptr<function, vec3f>, k: f32) { (*p).x += k; p.y *= 2; *p = *p + 1; }\n"
    "fn len(p: ptr<storage, array<vec3f>, read_write>) -> u32 { return arrayLength(p); }\n"
    "fn light(l: Light, at: vec3f) -> vec3f { let d = l.pos - at; return l.color * max(dot(no"
    "rmalize(d), l.dir), 0) / dot(d, d) * l.power; }\n"
    "fn sw(i: i32) -> i32 { switch i { case 1, 2: { return 5; } case default: { } case 7 { re"
    "turn -i; } } var j = 0; loop { if j > 4 { break; } if j == 2 { j += 2; continue; } conti"
    "nuing { j++; break if j > 10; } } return j << 2u; }\n"
    "@compute @workgroup_size(wg, 2) fn main(@builtin(global_invocation_id) id: vec3u, @built"
    "in(local_invocation_index) li: u32) {\n"
    "  var acc = vec3f();\n"
    "  for (var i = 0u; i < scene.count; i++) { acc += light(scene.lights[i], data[id.x]); }\n"
    "  var v = data[id.x]; bump(&v, PI * scale);\n"
    "  data[id.x] = v + acc * scene.n + hash(vec2f(id.xy)) + rand();\n"
    "  data[id.y].y = table[id.x] + m[1].x;\n"
    "  tail.items[id.x][id.y] = 4u / id.z;\n"
    "  let old = atomicAdd(&tail.n, 1u); atomicStore(&shared_[li], old);\n"
    "  let r = atomicCompareExchangeWeak(&shared_[0], 1u, 2u); if r.exchanged { big[0] = vec3"
    "f(1); }\n"
    "  workgroupBarrier();\n"
    "  let q = &big[li]; (*q).z = frexp(v.x).fract + modf(v).whole.x;\n"
    "  let i3 = vec3i(v); let sum = i3 + 5 * i3 / vec3i(id);\n"
    "  textureStore(out, id.xy, vec4f(vec3f(sum), 1.0) + textureLoad(tex, id.xy, 0) + texture"
    "SampleLevel(tex, smp, vec2f(.5), 0.0));\n"
    "  data[ro[id.x]] = select(v, acc, v < acc) + f32(sw(i32(li))) + f32(f16(v.x)) + f32(len("
    "&data));\n"
    "  while (li < 4u && ro[0] == 5) { data[1].x += 1; }\n"
    "  let h = vec3h(v); var hh = h * 2h; hh.x = 1h; data[3] = vec3f(hh);\n"
    "}\n"
    "struct VO { @builtin(position) p: vec4f, @location(0) uv: vec2f, @location(1) @interpola"
    "te(flat) id: u32, @location(2) n: vec3f }\n"
    "@vertex fn vs(@location(0) p: vec3f, @location(1) c: vec4u, @builtin(vertex_index) vi: u"
    "32) -> VO {\n"
    "  var o: VO; var pos = array<vec2f, 3>(vec2f(0, 1), vec2f(1, 1), vec2(0, 0));\n"
    "  o.p = scene.proj * scene.view * vec4f(p, 1); o.uv = pos[vi]; o.id = c.x; o.n = scene.n"
    " * p; return o; }\n"
    "@fragment fn fs(i: VO, @builtin(front_facing) ff: bool) -> @location(0) vec4f {\n"
    "  let n = normalize(select(-i.n, i.n, ff)); if (i.uv.x < 0.1) { discard; }\n"
    "  return textureSample(tex, smp, i.uv) * vec4f(n * dpdx(i.uv.x), 1) + V(fwidth(i.p.xyz),"
    " 0); }\n";

static const WgslCaps caps = {.f16 = true, .dual_source = true, .clip_distances = true};

/**
 * Compile a source and return what is wrong with it: "line:column text", or nothing.
 * @param source (Str)
 * @param out (char*) 300 bytes
 * @return (Str)
 */
static Str wrong(Str source, char* out) {
    WgslModule* m        = wgsl_parse(source, &caps);
    const WgslMessage* e = wgsl_error(m);
    out[0]               = 0;
    if (e)
        snprintf(out, 300, "%u:%u " STR_FMT, e->line, e->column, STR_ARG(e->text));
    wgsl_free(m);
    return str_c(out);
}

/**
 * Write an entry point with every binding in a slot of its own; false: it is not possible.
 * @param m (const WgslModule*)
 * @param e (const WgslEntry*)
 * @param msl (Buf*)
 * @param out (WgslEmitOut*)
 * @return (bool)
 */
static bool emit(const WgslModule* m, const WgslEntry* e, Buf* msl, WgslEmitOut* out) {
    static WgslSlot slots[1024];
    static WgslFetch fetch[256];
    Buf log   = {0};
    size_t nf = 0;
    for (size_t i = 0; i < e->bindings.n && i < ARRAY_LEN(slots); i++)
        slots[i] = (WgslSlot){e->bindings.p[i].group, e->bindings.p[i].binding, (u8)(i % 30)};
    for (size_t i = 0; e->stage == WGSL_VERTEX && i < e->in.n && nf < ARRAY_LEN(fetch); i++)
        fetch[nf++] = (WgslFetch){
            .location = e->in.p[i].location, .bytes = 4, .n = 4, .slot = 29, .stride = 16};
    const WgslEmitIn in = {.slots           = slots,
                           .nslots          = MIN(e->bindings.n, ARRAY_LEN(slots)),
                           .fetch           = fetch,
                           .nfetch          = nf,
                           .mask            = 5,
                           .colors          = 255,
                           .max_invocations = 256,
                           .max_size        = {256, 256, 64},
                           .max_storage     = 16384};
    Buf spirv           = {0};
    wgsl_spirv(m, e, &in, &spirv, out, &log);
    buf_free(&spirv);
    const bool ok = wgsl_emit(m, e, &in, msl, out, &log);
    buf_free(&log);
    return ok;
}

/**
 * Compile a source with one entry point and return its text in Metal's language.
 * @param source (const char*)
 * @param msl (Buf*)
 * @return (Str)
 */
static Str text_of(const char* source, Buf* msl) {
    WgslModule* m = wgsl_parse(str_c(source), &caps);
    WgslEmitOut out;
    size_t n;
    const WgslEntry* e = wgsl_entries(m, &n);
    msl->n             = 0;
    CHECK(n == 1 && emit(m, e, msl, &out));
    wgsl_free(m);
    return buf_str(msl);
}

/**
 * What is right passes, and what is wrong is found where it is.
 * @return (void)
 */
static void test_table(void) {
    static const struct {
        const char *source, *wrong;
    } cases[] = {
        {"", ""},
        {"fn f() -> i32 { return 1.5; }",
         "1:24 wrong type: 'abstract-float' where 'i32' is needed"},
        {"fn f() {\n  let a = b;\n}", "2:11 'b' is not declared"},
        {"const a = 1 / 0;", "1:13 division by zero"},
        {"const a = b; const b = a;", "1:7 'a' depends on itself"},
        {"fn f() { g(); } fn g() { f(); }", "1:4 'f' calls itself"},
        {"const a: i32 = 2147483648;", "1:16 2147483648 is out of range"},
        {"const a = array(1, 2)[2];", "1:23 the index 2 is out of bounds"},
        {"const_assert 1 + 2 * 3 == 7 && vec3(1, 2, 3).zx.y == 1;", ""},
        {"const_assert (1u << 3u) == 8u && ~0u == 4294967295u && -7 / 2 == -3;", ""},
        {"const_assert abs(dot(normalize(vec2f(3, 4)), vec2f(1, 0)) - 0.6) < 1e-6;", ""},
        {"const_assert extractBits(-1i, 3u, 5u) == -1 && countOneBits(7u) == 3u;", ""},
        {"const_assert pack4x8unorm(vec4f(1, 0, 1, 0)) == 0x00ff00ffu;", ""},
        {"const_assert pack2x16float(vec2f(1, -2)) == 0xc0003c00u;", ""},
        {"const_assert determinant(mat3x3<f32>(2, 0, 0, 0, 3, 0, 0, 0, 4)) == 24;", ""},
        {"const_assert 1 > 2;", "1:16 const_assert failed"},
        {"fn f(a: bool, b: bool, c: bool) -> bool { return a && b || c; }",
         "1:57 mixing these operators needs parentheses"},
        {"struct A { a: array<i32>, b: i32 }",
         "1:12 only the last member can be an array without a length"},
        {"var<uniform> a: i32;", "1:14 'a' needs @group and @binding"},
        {"@group(0) @binding(0) var<uniform> a: bool;",
         "1:36 'a' cannot have this type in memory that others see"},
        {"@fragment fn f() { _ = textureStore; }", "1:24 'textureStore' is no value"},
        {"@vertex fn f() {}", "1:12 a vertex shader has to give a position"},
        {"@compute fn f() {}", "1:13 @workgroup_size is for compute shaders, and they need it"},
        {"@compute @workgroup_size(1) fn f() { let a = dpdx(1.0); }",
         "1:32 this uses something that is not there in its stage"},
        {"@fragment fn f(@location(0) a: u32) {}",
         "1:29 whole numbers between stages need @interpolate(flat)"},
        {"fn f() { loop { } }", "1:10 this loop never ends"},
        {"fn f() { loop { if true { continue; } let a = 1; continuing { _ = a; break if true; } } "
         "}",
         "1:67 a continue above skips 'a'"},
        {"fn f() { loop { let a = 1; if a > 0 { continue; } continuing { _ = a; break if true; } } "
         "}",
         ""},
        {"/* a", "1:1 this comment does not end"},
        {"var<private> a: array<vec2<i32>, 4>; fn f() { if a[1].x < 3 && a[2].y > 4 { } }", ""}};

    char text[300];
    for (size_t i = 0; i < ARRAY_LEN(cases); i++)
        CHECK_STR(wrong(str_c(cases[i].source), text), str_c(cases[i].wrong));
}

/**
 * All that there is goes through, and none of its names comes out.
 * @return (void)
 */
static void test_everything(void) {
    WgslModule* m = wgsl_parse(str_c(everything), &caps);
    size_t n;
    char text[300];
    CHECK_STR(wrong(str_c(everything), text), S(""));
    const WgslEntry* e = wgsl_entries(m, &n);
    CHECK(n == 3);
    for (size_t i = 0; i < n; i++) {
        Buf msl = {0};
        WgslEmitOut out;
        CHECK(emit(m, &e[i], &msl, &out));
        CHECK(str_find(buf_str(&msl), S("scene")) < 0 && str_find(buf_str(&msl), S("light")) < 0);
        CHECK(i || (out.workgroup[0] == 8 && out.workgroup[1] == 2 && out.workgroup[2] == 1));
        buf_free(&msl);
    }
    CHECK(wgsl_overrides(m, &n)[0].id == 7 && n == 2);
    wgsl_free(m);
}

/**
 * A pipeline is told what it has to know.
 * @return (void)
 */
static void test_reflection(void) {
    WgslModule* m = wgsl_parse(
        S("struct U { a: vec3f, b: f32, c: mat3x3f }"
          "@group(1) @binding(7) var<uniform> u: U; @group(0) @binding(2) var t: texture_cube<f32>;"
          "@group(0) @binding(3) var s: sampler; @group(3) @binding(0) var other: sampler;"
          "fn look() -> vec4f { return textureSample(t, s, u.a); }"
          "@fragment fn f(@location(3) @interpolate(linear, sample) x: vec2f) -> @location(1) vec4f"
          "{ return look() + x.x; }"),
        &caps);
    size_t n;
    const WgslEntry* e = wgsl_entries(m, &n);
    CHECK(n == 1 && e->bindings.n == 3 && e->in.n == 1 && e->out.n == 1 && e->pairs.n == 1);
    for (size_t i = 0; n == 1 && i < e->bindings.n; i++) {
        const WgslBinding* b = &e->bindings.p[i];
        if (b->kind == WGSL_BIND_UNIFORM)
            CHECK(b->group == 1 && b->binding == 7 && b->min_size == 64);
        else if (b->kind == WGSL_BIND_TEXTURE)
            CHECK(b->dim == WGSL_CUBE && b->filtered && b->gives == WGSL_F32);
        else
            CHECK(b->kind == WGSL_BIND_SAMPLER && b->group == 0);
    }
    CHECK(n == 1 && e->in.p[0].location == 3 && e->in.p[0].interpolation == WGSL_LINEAR &&
          e->in.p[0].sampling == WGSL_SAMPLE && e->out.p[0].location == 1);
    wgsl_free(m);
}

/**
 * Indices stay inside, and loops end.
 * @return (void)
 */
static void test_safety(void) {
    Buf b = {0};
    Str t = text_of("@group(0) @binding(0) var<storage, read_write> a: array<vec4f>;"
                    "@compute @workgroup_size(1) fn f(@builtin(global_invocation_id) i: vec3u) {"
                    "var l: array<i32, 5>; l[i.x] = 1; a[i.y][i.z] = f32(l[i.y]); }",
                    &b);
    CHECK(str_find(t, S("min(uint(v3[0]),4u)")) >= 0);
    CHECK(str_find(t, S("/16u")) >= 0 || str_find(t, S("/16llu")) >= 0);
    CHECK(str_find(t, S(",3u)")) >= 0);
    t = text_of("@group(0) @binding(0) var<storage, read_write> a: array<u32>;"
                "@compute @workgroup_size(1) fn f() { while a[0] != 1u { a[1]++; } }",
                &b);
    CHECK(str_find(t, S("&&++g.turns<")) >= 0);
    t = text_of("@compute @workgroup_size(1) fn f() { var s = 0; for (var i = 0; i < 9; i++) "
                "{ s += i; } }",
                &b);
    CHECK(str_find(t, S("++g.turns<")) < 0);
    t = text_of("@compute @workgroup_size(1) fn f() { var s = 0; for (var i = 0; i < 9; i++) "
                "{ s += i; i = 0; } }",
                &b);
    CHECK(str_find(t, S("++g.turns<")) >= 0);
    buf_free(&b);
}

/**
 * Compile a source that wants to take too much; that has to end soon, one way or the other.
 * @param b (const Buf*)
 * @return (void)
 */
static void hostile(const Buf* b) {
    const f64 t0  = cpu_ms();
    WgslModule* m = wgsl_parse(buf_str(b), &caps);
    size_t n;
    const WgslEntry* e = wgsl_entries(m, &n);
    for (size_t i = 0; i < n && i < 4; i++) {
        Buf msl = {0};
        WgslEmitOut out;
        emit(m, &e[i], &msl, &out);
        CHECK(msl.n < 40u << 20);
        buf_free(&msl);
    }
    wgsl_free(m);
    CHECK(cpu_ms() - t0 < 5000);
}

/**
 * Sources that are deep, long or grow when they are written out.
 * @return (void)
 */
static void test_hostile(void) {
    static const char* const repeated[][3] = {
        {"const a = ", "(", "1;"},
        {"const a = ", "-", "1;"},
        {"const a = 1", "+1", ";"},
        {"const a = 1", "+(1", ";"},
        {"fn f() {", "{", "}"},
        {"fn f() {", "if true {", "}"},
        {"alias a = ", "array<", "i32"},
        {"fn f(a: i32) { var b = a", "+a*a", "; }"},
        {"fn f() { var a = vec4f(); a = a", ".xyzw", "; }"},
        {"", "@must_use ", "fn f() {}"},
        {"", "fn", ""},
        {"/*", "/*", ""},
        {"fn f() { switch 1 { default: {} ", "case 1: {}", "} }"},
        {"fn f(a: i32) { ", "if a < 1 { } else ", "{ } }"}};
    for (size_t i = 0; i < ARRAY_LEN(repeated); i++) {
        Buf b = {0};
        buf_puts(&b, str_c(repeated[i][0]));
        for (int k = 0; k < 100000; k++)
            buf_puts(&b, str_c(repeated[i][1]));
        buf_puts(&b, str_c(repeated[i][2]));
        hostile(&b);
        buf_free(&b);
    }
    Buf b = {0};
    buf_puts(&b, S("const c0 = array(1, 2, 3, 4);"));
    for (int i = 1; i < 30; i++)
        buf_printf(&b, "const c%d = array(c%d, c%d, c%d, c%d);", i, i - 1, i - 1, i - 1, i - 1);
    hostile(&b);
    b.n = 0;
    buf_puts(&b, S("fn f0(a: i32) -> i32 { return a; }"));
    for (int i = 1; i < 60; i++)
        buf_printf(&b, "fn f%d(a: i32) -> i32 { return f%d(f%d(a)); }", i, i - 1, i - 1);
    buf_puts(&b, S("@compute @workgroup_size(1) fn m() { _ = f59(1); }"));
    hostile(&b);
    b.n = 0;
    buf_puts(&b, S("struct s0 { a: vec4f }"));
    for (int i = 1; i < 30; i++)
        buf_printf(&b, "struct s%d { a: array<s%d, 9999> }", i, i - 1);
    hostile(&b);
    buf_free(&b);
}

/**
 * Damage the source at random and compile what comes out.
 * @return (void)
 */
static void test_damaged(void) {
    enum { ROUNDS = 40000 };

    static const char* const pieces[] = {
        "[",       "]",      "(",       ")",      "{",       "}",         ";",        "vec4<",
        "mat3x3f", "i32",    "=",       "+",      "1.5",     "0",         "999999",   "&",
        "*",       "->",     "struct ", "loop {", "array<",  "ptr<",      "function", "atomic<u32>",
        "@id(1) ", "const ", "let ",    ".xy",    ",",       "override ", "",         "",
        "",        ":",      "++",      ">>",     "return ", "data",      "scene",    "\xE2\x80"};
    const Str s     = str_c(everything);
    const f64 until = now_ms() + 30000;
    int good        = 0;
    srand(7);
    for (int i = 0; i < ROUNDS && now_ms() < until; i++) {
        Buf b = {0};
        buf_puts(&b, s);
        for (int k = (int)(rand() % 2); k >= 0; k--) {
            const size_t at = (size_t)rand() % b.n, cut = (size_t)rand() % (i % 2 ? 12 : 3);
            Buf next = {0};
            buf_puts(&next, str_sub(buf_str(&b), 0, at));
            buf_puts(&next, str_c(pieces[(size_t)rand() % ARRAY_LEN(pieces)]));
            buf_puts(&next, str_sub(buf_str(&b), MIN(at + cut, b.n), b.n));
            buf_free(&b);
            b = next;
        }
        if (rand() % 4 == 0)
            b.p[(size_t)rand() % b.n] = (char)rand();
        WgslModule* m = wgsl_parse(buf_str(&b), &caps);
        size_t n;
        const WgslEntry* e = wgsl_entries(m, &n);
        good += !wgsl_error(m);
        for (size_t k = 0; k < n; k++) {
            Buf msl = {0};
            WgslEmitOut out;
            emit(m, &e[k], &msl, &out);
            buf_free(&msl);
        }
        wgsl_free(m);
        buf_free(&b);
    }
    printf("%d damaged sources were still right\n", good);
}

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    test_table();
    test_everything();
    test_reflection();
    test_safety();
    test_hostile();
    test_damaged();
    TEST_DONE();
}
