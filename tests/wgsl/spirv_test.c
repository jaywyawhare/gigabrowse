#include "wgsl.h"
#include "../../src/wgsl/spv.h"
#include "../test.h"
#include "../engine/webgpu_cases.h"

static const char* const extra[] = {
    "struct L { pos: vec3f, power: f32, dir: vec3f }"
    "struct Scene { view: mat4x4f, n: mat3x3f, lights: array<L, 4>, count: u32, y: vec2f }"
    "@group(0) @binding(0) var<uniform> scene: Scene;"
    "@group(0) @binding(1) var<storage, read_write> data: array<vec3f>;"
    "struct Tail { n: atomic<u32>, items: array<vec4u> }"
    "@group(1) @binding(0) var<storage, read_write> tail: Tail;"
    "@group(1) @binding(1) var<storage, read_write> grid: array<mat3x3f, 4>;"
    "@id(7) override scale: f32 = 2.0; override wg = 8u;"
    "const table = array(1.0, 2.0, 3.5); const m = mat2x2(1, 2, 3, 4);"
    "var<private> seed: u32 = 12u; var<workgroup> shared_: array<atomic<u32>, wg * 2>;"
    "var<workgroup> big: array<vec3f, 64>;"
    "fn rand() -> f32 { seed = seed * 1664525u + 1013904223u; return f32(seed) / 4294967296.0; }"
    "fn bump(p: ptr<function, vec3f>, k: f32) { (*p).x += k; p.y *= 2; *p = *p + 1; }"
    "fn pass_on(p: ptr<function, vec3f>) { bump(p, 1); }"
    "fn len(p: ptr<storage, array<vec3f>, read_write>) -> u32 { return arrayLength(p); }"
    "fn at(p: ptr<storage, vec3f, read_write>, i: u32) -> f32 { return (*p)[i]; }"
    "fn sum(p: ptr<workgroup, array<vec3f, 64>>) -> vec3f { return (*p)[3] + p[4]; }"
    "fn sw(i: i32) -> i32 { switch i { case 1, 2: { return 5; } case default: { }"
    "case 7 { return -i; } } var j = 0; loop { if j > 4 { break; } if j == 2 { j += 2; continue; }"
    "continuing { j++; break if j > 10; } } return j << 2u; }"
    "@compute @workgroup_size(wg, 2) fn main(@builtin(global_invocation_id) id: vec3u,"
    "@builtin(local_invocation_index) li: u32) {"
    "var acc = vec3f();"
    "for (var i = 0u; i < scene.count; i++) { acc += scene.lights[i].pos * data[id.x]; }"
    "var v = data[id.x]; pass_on(&v); var l = scene.lights; l[id.x].power += 1;"
    "data[id.x] = v + acc * scene.n + rand() + l[id.y].power;"
    "data[id.y].y = table[id.x] + m[1].x + at(&data[id.z], id.x);"
    "tail.items[id.x][id.y] = 4u / id.z; grid[id.x][id.y][id.z] = at(&data[2], 1u);"
    "grid[1] = grid[0] * grid[1] + grid[2] - grid[3]; grid[2] = transpose(grid[1]) * 2.0;"
    "let old = atomicAdd(&tail.n, 1u); atomicStore(&shared_[li], old);"
    "let r = atomicCompareExchangeWeak(&shared_[0], 1u, 2u); if r.exchanged { big[0] = vec3f(1); }"
    "workgroupBarrier(); storageBarrier();"
    "let q = &big[li]; (*q).z = frexp(v.x).fract + modf(v).whole.x + sum(&big).x;"
    "let c = workgroupUniformLoad(&big[0]);"
    "let i3 = vec3i(v) + vec3i(c); let total = i3 + 5 * i3 / vec3i(id);"
    "data[id.x] = select(v, acc, v < acc) + f32(sw(i32(li))) + f32(len(&data)) + vec3f(total);"
    "while (li < 4u && grid[0][0].x == 5) { data[1].x += 1; }"
    "}",
    "@group(0) @binding(0) var t2: texture_2d<f32>;"
    "@group(0) @binding(1) var s: sampler;"
    "@group(0) @binding(2) var out: texture_storage_2d<rgba8unorm, write>;"
    "@group(0) @binding(3) var ta: texture_2d_array<f32>;"
    "@group(0) @binding(4) var t1: texture_1d<u32>;"
    "@group(0) @binding(5) var t3: texture_3d<i32>;"
    "@group(0) @binding(6) var cube: texture_cube<f32>;"
    "@group(0) @binding(7) var cubes: texture_cube_array<f32>;"
    "@group(0) @binding(8) var ms: texture_multisampled_2d<f32>;"
    "@group(0) @binding(9) var d: texture_depth_2d;"
    "@group(0) @binding(10) var da: texture_depth_2d_array;"
    "@group(0) @binding(11) var cmp: sampler_comparison;"
    "@group(0) @binding(12) var io: texture_storage_2d_array<r32uint, read_write>;"
    "@group(0) @binding(13) var wide: texture_storage_3d<rg32float, read>;"
    "fn look(t: texture_2d<f32>, by: sampler, at: vec2f) -> vec4f { return "
    "textureSample(t, by, at) + textureSampleBias(t, by, at, 1, vec2i(1, -1)); }"
    "@fragment fn f(@location(0) uv: vec3f, @builtin(sample_index) i: u32) -> @location(0) vec4f {"
    "var c = look(t2, s, uv.xy) + textureSampleLevel(t2, s, uv.xy, 2);"
    "c += textureSampleGrad(cube, s, uv, uv, uv) + textureSample(cubes, s, uv, 3);"
    "c += textureSample(ta, s, uv.xy, 1u, vec2i(1)) + textureSampleBaseClampToEdge(t2, s, uv.xy);"
    "c += textureGather(1, t2, s, uv.xy) + textureGather(d, s, uv.xy);"
    "c += textureGatherCompare(da, cmp, uv.xy, 1, 0.5);"
    "c.x += textureSampleCompare(d, cmp, uv.xy, 0.5) + textureSampleCompareLevel(da, cmp, uv.xy, "
    "0, 0.5);"
    "c.y += textureSample(d, s, uv.xy) + textureSampleLevel(d, s, uv.xy, 1u);"
    "c += textureLoad(t2, vec2i(-1, 4), 9) + textureLoad(ms, vec2u(1), i) + textureLoad(ta, "
    "vec2u(1), 7, 0);"
    "c += vec4f(textureLoad(t1, 3, 0)) + vec4f(textureLoad(t3, vec3i(1), 0)) + textureLoad(d, "
    "vec2u(0), 0);"
    "let size = textureDimensions(t2) + textureDimensions(t2, 1) + textureDimensions(ms);"
    "c.x += f32(size.x + textureDimensions(t1) + textureDimensions(t3).z + "
    "textureDimensions(cubes).x);"
    "c.y += f32(textureNumLayers(ta) + textureNumLayers(cubes) + textureNumLevels(t2) + "
    "textureNumSamples(ms));"
    "let v = textureLoad(io, vec2u(1), 2); textureStore(io, vec2u(1), 2, v + 1);"
    "textureStore(out, vec2i(2, 3), c); c += textureLoad(wide, vec3u(0));"
    "c.z += dpdx(uv.x) + dpdyFine(uv.y) + fwidthCoarse(uv.z); if c.z > 100 { discard; }"
    "return c; }",
    "@compute @workgroup_size(1) fn main() { var a = vec4i(-3, 4, 5, 6); var u = vec4u(a);"
    "var x = vec3f(0.5); var n = countLeadingZeros(a) + countTrailingZeros(a) + abs(a) + sign(a);"
    "n += firstLeadingBit(a) + firstTrailingBit(a) + reverseBits(a) + extractBits(a, 2u, 3u);"
    "n += insertBits(a, n, 2u, 3u) + clamp(a, vec4i(0), vec4i(2)) + max(a, n) + min(a, n);"
    "u += countLeadingZeros(u) + countTrailingZeros(u) + clamp(u, u, u) + firstLeadingBit(u);"
    "u += unpack4xU8(u.x) + vec4u(pack4xI8(a) + pack4xU8(u) + pack4xI8Clamp(a) + pack4xU8Clamp(u));"
    "n += unpack4xI8(u.x) + dot4I8Packed(u.x, u.y) + i32(dot4U8Packed(u.x, u.y)) + dot(a, n);"
    "x += smoothstep(x, x, x) + mix(x, x, 0.5) + mix(x, x, x) + faceForward(x, x, x) + cross(x, x);"
    "x += reflect(x, x) + refract(x, x, 0.5) + normalize(x) + atan2(x, x) + ldexp(x, vec3i(2));"
    "x += x % 0.5 + sqrt(x) + tanh(x) + fract(x) + quantizeToF16(x) + saturate(x) + sign(x);"
    "x.x += length(x) + distance(x, x) + determinant(mat2x2f(1, 2, 3, 4)) + length(x.y);"
    "var b = any(a > n) || all(x > x); b = b && select(b, !b, b); _ = n; _ = u; _ = b; _ = x;"
    "let g = mat2x3f(x, x); let h = g * vec2f(1) + x * 2; let k = vec2f(1, 1) * 2 + h.xy;"
    "var j = 0u; j += (u32(k.x) + u32(-1.5) + bitcast<u32>(1.0)) >> (j + 40u); _ = j; _ = f32(b); "
    "}",
    "enable clip_distances;"
    "struct V { @builtin(position) @invariant p: vec4f, @location(0) @interpolate(linear, centroid)"
    "a: f32, @location(1) @interpolate(flat, either) n: i32, @builtin(clip_distances) c: "
    "array<f32, 2> }"
    "@vertex fn v(@location(0) p: vec2f, @location(1) n: vec2i, @builtin(vertex_index) i: u32,"
    "@builtin(instance_index) k: u32) -> V { var o: V; o.p = vec4f(p, 0, 1); o.n = n.x + i32(i + "
    "k);"
    "o.c[1] = p.x; return o; }"
    "@fragment fn f(@location(0) @interpolate(linear, centroid) a: f32,"
    "@location(1) @interpolate(flat, either) n: i32, @builtin(sample_mask) m: u32,"
    "@builtin(position) p: vec4f) -> @builtin(sample_mask) u32 { return m & u32(n); }",
    NULL};

static int checked, bad;
static bool validator;

/**
 * Let spirv-val judge a module, where that program is there.
 * @param spirv (const Buf*)
 * @param source (const char*)
 * @return (void)
 */
static void judge(const Buf* spirv, const char* source) {
    char path[64], command[160];
    if (!validator)
        return;
    snprintf(path, sizeof path, "/tmp/spirv_test_%d.spv", checked);
    snprintf(command, sizeof command, "spirv-val --target-env vulkan1.3 --scalar-block-layout %s",
             path);
    CHECK(file_write(path, buf_str(spirv)));
    const bool ok = system(command) == 0;
    CHECK(ok);
    if (!ok) {
        bad++;
        printf("%s\n%.300s\n", path, source);
    } else {
        remove(path);
    }
}

/**
 * Write every entry point of a source as SPIR-V, and judge it.
 * @param source (const char*)
 * @return (void)
 */
static void translate(const char* source) {
    const WgslCaps caps      = {.dual_source = true, .clip_distances = true};
    WgslModule* m            = wgsl_parse(str_c(source), &caps);
    const WgslMessage* wrong = wgsl_error(m);
    if (wrong)
        printf("%u:%u " STR_FMT "\n%.300s\n", wrong->line, wrong->column, STR_ARG(wrong->text),
               source);
    size_t n;
    const WgslEntry* e = wgsl_entries(m, &n);
    CHECK(!wrong && n);
    for (size_t i = 0; i < n; i++) {
        WgslSlot slots[64];
        for (size_t k = 0; k < e[i].bindings.n && k < ARRAY_LEN(slots); k++)
            slots[k] = (WgslSlot){e[i].bindings.p[k].group, e[i].bindings.p[k].binding, (u8)k};
        const WgslEmitIn in = {.slots           = slots,
                               .nslots          = MIN(e[i].bindings.n, ARRAY_LEN(slots)),
                               .points          = i == 0,
                               .mask            = checked % 2 ? 5 : UINT32_MAX,
                               .colors          = 255,
                               .max_invocations = 256,
                               .max_size        = {256, 256, 64},
                               .max_storage     = 16384};
        Buf spirv = {0}, log = {0};
        WgslEmitOut out;
        const bool ok = wgsl_spirv(m, &e[i], &in, &spirv, &out, &log);
        CHECK(ok);
        checked++;
        if (ok)
            judge(&spirv, source);
        else
            printf(STR_FMT "\n%.300s\n", STR_ARG(buf_str(&log)), source);
        buf_free(&spirv);
        buf_free(&log);
    }
    wgsl_free(m);
}

/**
 * What cannot be written is refused with a reason.
 * @return (void)
 */
static void test_refused(void) {
    static const char source[] = "enable f16; @compute @workgroup_size(1) fn f() { var a = 1h; }";
    const WgslCaps caps        = {.f16 = true};
    WgslModule* m              = wgsl_parse(str_c(source), &caps);
    size_t n;
    const WgslEntry* e  = wgsl_entries(m, &n);
    const WgslEmitIn in = {.max_invocations = 256, .max_size = {256, 256, 64}};
    Buf spirv = {0}, log = {0};
    WgslEmitOut out;
    CHECK(n == 1 && !wgsl_spirv(m, e, &in, &spirv, &out, &log) && log.n);
    buf_free(&spirv);
    buf_free(&log);
    wgsl_free(m);
}

/**
 * Check that a program whose SPIR-V would need an instruction longer than one can be is refused.
 * @param source (const char*) ending with 0
 * @return (void)
 */
static void too_long(const char* source) {
    const WgslCaps caps = {0};
    WgslModule* m       = wgsl_parse(str_c(source), &caps);
    size_t n;
    const WgslEntry* e  = wgsl_entries(m, &n);
    WgslSlot slots[]    = {{0, 0, 0}};
    const WgslEmitIn in = {
        .slots = slots, .nslots = 1, .max_invocations = 256, .max_size = {256, 256, 64}};
    Buf spirv = {0}, log = {0};
    WgslEmitOut out;
    CHECK(!wgsl_error(m) && n == 1);
    CHECK(n == 1 && !wgsl_spirv(m, e, &in, &spirv, &out, &log));
    buf_putc(&log, 0);
    CHECK(strstr(log.p, "too long for SPIR-V") != NULL);
    buf_free(&spirv);
    buf_free(&log);
    wgsl_free(m);
}

/**
 * Lengths of instructions do not wrap: a large constant is refused, and an instruction of very
 * many operands, as a switch or an entry point could be, is seen.
 * @return (void)
 */
static void test_too_long(void) {
    static const char large[] =
        "@group(0) @binding(0) var<storage, read_write> o: array<u32>;"
        "const k = array<u32, 65536>();"
        "@compute @workgroup_size(1) fn main(@builtin(local_invocation_index) i: u32) {"
        "o[0] = k[i]; }";
    too_long(large);
    u32* many   = xcalloc(UINT16_MAX, sizeof *many);
    Words words = {0};
    spv_put(&words, OP_SWITCH, many, UINT16_MAX - 1);
    CHECK(spv_whole(&words) && words.n == UINT16_MAX);
    spv_put(&words, OP_SWITCH, many, UINT16_MAX);
    CHECK(!spv_whole(&words));
    vec_free(&words);
    free(many);
}

/**
 * Run all tests.
 * @return (int)
 */
int main(void) {
    validator = system("spirv-val --version > /dev/null 2>&1") == 0;
    for (size_t i = 0; extra[i]; i++)
        translate(extra[i]);
    for (const Case* c = sums; c->name; c++) {
        Buf b = {0};
        buf_printf(&b, "@group(0) @binding(0) var<storage, read_write> o: array<%s>;%s",
                   c->floats ? "f32" : "i32", c->code);
        buf_putc(&b, 0);
        translate(b.p);
        buf_free(&b);
    }
    for (const Drawing* c = drawings; c->name; c++)
        translate(c->code);
    test_refused();
    test_too_long();
    printf("%d programs, %s\n", checked, validator ? "validated" : "spirv-val is not there");
    CHECK(!bad);
    TEST_DONE();
}
