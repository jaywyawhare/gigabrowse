#include "webgpu_lab.h"
#include "sandbox.h"
#include "../sandbox/children.h"
#include "../media/make.h"
#include "../media/standin.h"

#define LAB                                                                                        \
    "<body style='margin:0'><script>"                                                              \
    "let d, out = '';"                                                                             \
    "const say = f => { out = ''; f().then(x => out = String(x), e => out = 'threw ' + e) };"      \
    "async function start() { if (d) return; d = await (await navigator.gpu.requestAdapter())"     \
    ".requestDevice(); }"                                                                          \
    "async function module(code) { const m = d.createShaderModule({code});"                        \
    "const i = await m.getCompilationInfo(); if (i.messages.length) { const x = i.messages[0];"    \
    "throw x.lineNum + ':' + x.linePos + ' ' + x.message; } return m; }"                           \
    "async function values(buffer, size, F) { const r = d.createBuffer({size, usage: 9}),"         \
    "e = d.createCommandEncoder(); e.copyBufferToBuffer(buffer, 0, r, 0, size);"                   \
    "d.queue.submit([e.finish()]); await r.mapAsync(1);"                                           \
    "return new F(r.getMappedRange().slice(0)); }"                                                 \
    "async function compute(code, n, float, input, groups = 1) { await start();"                   \
    "d.pushErrorScope('validation'); const m = await module("                                      \
    "'@group(0) @binding(0) var<storage, read_write> o: array<' + (float ? 'f32' : 'i32') + '>;'"  \
    "+ code);"                                                                                     \
    "const p = d.createComputePipeline({layout: 'auto', compute: {module: m}});"                   \
    "const b = d.createBuffer({size: n * 4, usage: 132}), entries = [{binding: 0, resource: "      \
    "{buffer: b}}]; if (input) { const u = d.createBuffer({size: 256, usage: 72});"                \
    "d.queue.writeBuffer(u, 0, new Uint32Array(input));"                                           \
    "entries.push({binding: 1, resource: {buffer: u}}); }"                                         \
    "const e = d.createCommandEncoder(), c = e.beginComputePass(); c.setPipeline(p);"              \
    "c.setBindGroup(0, d.createBindGroup({layout: p.getBindGroupLayout(0), entries}));"            \
    "c.dispatchWorkgroups(groups); c.end(); d.queue.submit([e.finish()]);"                         \
    "const r = await values(b, n * 4, float ? Float32Array : Int32Array);"                         \
    "const wrong = await d.popErrorScope(); if (wrong) throw wrong.message;"                       \
    "return Array.from(r, v => float ? +v.toFixed(4) : v).join(); }"                               \
    "function source(width, height, texels) { const t = d.createTexture({size: [width, height],"   \
    "format: 'rgba8unorm', usage: 6}); d.queue.writeTexture({texture: t}, new Uint8Array(texels)," \
    "{bytesPerRow: width * 4}, [width, height]); return t; }"                                      \
    "async function draw(code, with_) { await start(); d.pushErrorScope('validation');"            \
    "const o = with_ || {}, m = await module(code), size = o.size || 4;"                           \
    "const t = d.createTexture({size: [size, size], format: 'rgba8unorm', usage: 17});"            \
    "const desc = {layout: 'auto', vertex: {module: m, buffers: o.buffers || []}, fragment: "      \
    "{module: m, targets: [{format: 'rgba8unorm'}]}, primitive: o.primitive || {}};"               \
    "if (o.depth) desc.depthStencil = {format: 'depth32float', depthWriteEnabled: true,"           \
    "depthCompare: 'less'}; const p = d.createRenderPipeline(desc);"                               \
    "const e = d.createCommandEncoder(), pass = {colorAttachments: [{view: t.createView(),"        \
    "loadOp: 'clear', storeOp: 'store'}]}; if (o.depth) pass.depthStencilAttachment = {view: "     \
    "d.createTexture({size: [size, size], format: 'depth32float', usage: 16}).createView(),"       \
    "depthClearValue: o.depth, depthLoadOp: 'clear', depthStoreOp: 'store'};"                      \
    "const c = e.beginRenderPass(pass); c.setPipeline(p); if (o.group) c.setBindGroup(0,"          \
    "d.createBindGroup({layout: p.getBindGroupLayout(0), entries: o.group()}));"                   \
    "(o.vertices || []).forEach((v, i) => { const b = d.createBuffer({size: v.byteLength, usage: " \
    "40}); d.queue.writeBuffer(b, 0, v); c.setVertexBuffer(i, b); });"                             \
    "c.draw(o.count || 3, o.instances || 1); c.end();"                                             \
    "const r = d.createBuffer({size: size * 256, usage: 9}); e.copyTextureToBuffer({texture: t},"  \
    "{buffer: r, bytesPerRow: 256}, [size, size]); d.queue.submit([e.finish()]);"                  \
    "await r.mapAsync(1); const x = new Uint8Array(r.getMappedRange());"                           \
    "const wrong = await d.popErrorScope(); if (wrong) throw wrong.message;"                       \
    "return (o.at || [[1, 1]]).map(([i, j]) => x.slice(j * 256 + i * 4, j * 256 + i * 4 + 4)"      \
    ".join()).join(' '); }"                                                                        \
    "async function taken(from, width, height, flipY) { await "                                    \
    "start();d.pushErrorScope('validation'); const t = d.createTexture({size: [width, "            \
    "height],format: 'rgba8unorm', usage: 19}), row = Math.ceil(width / 64) * 256, r = "           \
    "d.createBuffer({size: height * row, usage: 9});d.queue.copyExternalImageToTexture({source: "  \
    "from, flipY}, {texture: t}, [width, height]);const e = d.createCommandEncoder(); "            \
    "e.copyTextureToBuffer({texture: t}, {buffer: r,bytesPerRow: row}, [width, height]); "         \
    "d.queue.submit([e.finish()]); await r.mapAsync(1);const x = new "                             \
    "Uint8Array(r.getMappedRange()), all = [];for (let j = 0; j < height; j++) "                   \
    "all.push(...x.slice(j * row, j * row + width * 4));const wrong = await d.popErrorScope(); "   \
    "if (wrong) throw wrong.message; return all; }"                                                \
    "</script>"

static const Route routes[] = {
    {"/", "text/html", LAB, 0, 0, NULL, 0}, {"/v.mp4", "video/mp4", "@binary", 0, 0, NULL, 0}, {0}};

#define IN(n) "@group(0) @binding(1) var<uniform> in: array<vec4u, " #n ">;"
#define MAIN "@compute @workgroup_size(1) fn main() {"

typedef struct Case {
    const char *name, *code;
    int n;
    bool floats;
    const char *input, *want;
} Case;

static const Case sums[] = {
    {"whole numbers wrap and never trap",
     MAIN "var a = 2147483647; var b = -2147483647 - 1; var z = 0; var u = 4294967295u;"
          "o[0] = a + 1; o[1] = b - 1; o[2] = a * 2; o[3] = 7 / z; o[4] = 7 % z;"
          "o[5] = b / -1; o[6] = b % -1; o[7] = i32(u + 2u); o[8] = -7 / 2; o[9] = -7 % 2;"
          "o[10] = -b; o[11] = abs(b); }",
     12, false, "null",
     "-2147483648,2147483647,-2,7,0,-2147483648,0,1,-3,-1,-2147483648,-2147483648"},
    {"shifts and bits",
     MAIN "var a = -16; var u = 0x80000001u; var s = 33u; o[0] = a >> 2u; o[1] = i32(u >> 31u);"
          "o[2] = 1 << s; o[3] = i32(countOneBits(u)); o[4] = i32(reverseBits(u));"
          "o[5] = i32(firstLeadingBit(u)); o[6] = firstLeadingBit(-1); o[7] = firstTrailingBit(8);"
          "o[8] = i32(countLeadingZeros(1u)); o[9] = i32(countTrailingZeros(0u));"
          "o[10] = extractBits(a, 4u, 8u); o[11] = i32(extractBits(u, 31u, 9u));"
          "o[12] = i32(insertBits(0u, 15u, 4u, 4u)); o[13] = ~a; o[14] = ((a & 255) | 5) ^ 1; }",
     15, false, "null", "-4,1,2,2,-2147483647,31,-1,3,31,32,-1,1,240,15,244"},
    {"conversions",
     MAIN "var f = 3.9; var n = -3.9; var big = 1e20; var u = 4294967295u; var i = -1;"
          "o[0] = i32(f); o[1] = i32(n); o[2] = i32(big); o[3] = i32(u32(n)); o[4] = i32(u32(i));"
          "o[5] = i32(f32(u) / 65536.0); o[6] = i32(bool(f)) + i32(true);"
          "o[7] = bitcast<i32>(1.0); o[8] = i32(bitcast<f32>(0x40490fdbu) * 1000.0); }",
     9, false, "null", "3,-3,2147483520,0,-1,65536,2,1065353216,3141"},
    {"functions of numbers",
     MAIN
     "var a = 2.5; var b = -2.5; var c = 9.0; o[0] = floor(b); o[1] = ceil(b);"
     "o[2] = round(a); o[3] = trunc(b); o[4] = fract(b); o[5] = sqrt(c); o[6] = inverseSqrt(c);"
     "o[7] = pow(a, 2.0); o[8] = exp2(a - 0.5); o[9] = log2(c - 1.0); o[10] = sign(b);"
     "o[11] = clamp(c, a, 4.0); o[12] = mix(a, c, 0.5); o[13] = step(a, c);"
     "o[14] = smoothstep(0.0, 10.0, a); o[15] = saturate(a); o[16] = fma(a, 2.0, 1.0);"
     "o[17] = sin(c - 9.0) + cos(c - 9.0); o[18] = atan2(c, c); o[19] = degrees(a - a + 1.0);"
     "o[20] = ldexp(a, 2); o[21] = quantizeToF16(a); o[22] = a % 2.0; o[23] = b % 2.0; }",
     24, true, "null",
     "-3,-2,2,-2,0.5,3,0.3333,6.25,4,3,-1,4,5.75,1,0.1563,1,6,1,0.7854,57.2958,10,2.5,0.5,-0.5"},
    {"vectors and matrices",
     MAIN "var v = vec3f(1, 2, 3); var w = vec3f(4, 5, 6); var m = mat2x2f(1, 2, 3, 4);"
          "var r = mat3x2f(1, 2, 3, 4, 5, 6); o[0] = dot(v, w); let x = cross(v, w);"
          "o[1] = x.x; o[2] = x.y; o[3] = x.z; let a = m * vec2f(1, 1); o[4] = a.x; o[5] = a.y;"
          "let b = vec2f(1, 1) * m; o[6] = b.x; o[7] = b.y; let c = r * v; o[8] = c.x; o[9] = c.y;"
          "let t = transpose(r); o[10] = t[0].z; o[11] = t[1].x; let q = m * m; o[12] = q[1].y;"
          "o[13] = determinant(m); o[14] = length(vec2f(v.z, w.x)); o[15] = distance(v, w);"
          "o[16] = normalize(vec2f(v.z, w.x)).y; o[17] = reflect(vec2f(1, -1), vec2f(0, 1)).y;"
          "o[18] = (v.zyx * w.xxx).x; v.y += 10.0; o[19] = v.y; let k = 1u; m[k][k] = 9.0;"
          "o[20] = m[1].y; }",
     21, true, "null", "32,-3,6,-3,4,6,3,7,22,28,5,2,22,-2,5,5.1962,0.8,1,12,12,9"},
    {"vector choices",
     MAIN "var v = vec4i(1, -2, 3, -4); let p = v > vec4i(0); o[0] = i32(any(p));"
          "o[1] = i32(all(p)); let s = select(v, -v, p); o[2] = s.x; o[3] = s.y; o[4] = s.z;"
          "let m = max(v, vec4i(2)); o[5] = m.x; o[6] = m.z; o[7] = dot(v, v); }",
     8, false, "null", "1,0,-1,-2,-3,2,3,30"},
    {"control flow",
     "fn odd(n: i32) -> i32 { var s = 0; for (var i = 0; i < n; i++) { if i % 2 == 0 { continue; }"
     "if i > 7 { break; } s += i; } return s; }"
     "fn pick(n: i32) -> i32 { switch n { case 1, 2: { return 10; } case 5: { return 50; }"
     "default: { return -1; } } }" MAIN "var n = 100; o[0] = odd(n); o[1] = pick(n / 50);"
     "o[2] = pick(n / 20); o[3] = pick(n); var i = 0; var s = 0; loop { s += i; continuing {"
     "i++; break if i == 5; } } o[4] = s; while i > 0 { i -= 2; } o[5] = i;"
     "var hits = 0; var z = 0; if z != 0 && 1 / z > 0 { hits = 1; } if z == 0 || n / z > 0 {"
     "hits += 2; } o[6] = hits; }",
     7, false, "null", "16,10,50,-1,10,-1,2"},
    {"structures, arrays and pointers",
     "struct S { a: i32, b: array<vec2i, 3> } var<private> g: S;"
     "fn bump(p: ptr<function, S>) { (*p).a += 1; p.b[2].y = 7; }"
     "fn make(x: i32) -> S { return S(x, array(vec2i(x), vec2i(x + 1), vec2i(x + 2))); }"
     "fn add(p: ptr<private, S>) { p.a += 100; }" MAIN "var s = make(3); let c = s; bump(&s);"
     "o[0] = s.a; o[1] = s.b[2].y; o[2] = c.a; o[3] = c.b[2].y; g = s; add(&g); o[4] = g.a;"
     "var i = 7; o[5] = s.b[i].x; o[6] = s.b[i - 100].x; var t = array(5, 6, 7); let p = &t[1];"
     "*p = 60; o[7] = t[1]; o[8] = i32(arrayLength(&o)); }",
     9, false, "null", "4,7,3,5,104,5,5,60,9"},
    {"packing",
     MAIN "var a = vec4f(1, 0.5, 0, -1); var u = 0x80ff0001u;"
          "o[0] = i32(pack4x8unorm(a)); o[1] = i32(pack4x8snorm(a));"
          "o[2] = i32(pack2x16unorm(a.xy)); o[3] = i32(pack2x16float(vec2f(a.x, a.w)));"
          "let v = unpack4x8unorm(u); o[4] = i32(v.z * 255.0 + 0.5); let w = unpack4x8snorm(u);"
          "o[5] = i32(w.w * 127.0 - 0.5); o[6] = i32(unpack2x16float(0xc0003c00u).y); }",
     7, false, "null", "33023,-2130689921,-2147418113,-1140835328,255,-127,-2"},
    {"layout of uniforms",
     "struct U { a: f32, b: vec3f, c: f32, d: vec2f, e: mat3x3f, f: array<vec3f, 2>, g: u32 }"
     "@group(0) @binding(1) var<uniform> u: U;" MAIN
     "o[0] = i32(bitcast<u32>(u.a)); o[1] = i32(bitcast<u32>(u.b.x)); o[2] = "
     "i32(bitcast<u32>(u.c)); o[3] = i32(bitcast<u32>(u.d.y)); o[4] = i32(bitcast<u32>(u.e[1].x));"
     "o[5] = i32(bitcast<u32>(u.e[2].z)); o[6] = i32(bitcast<u32>(u.f[1].z)); o[7] = i32(u.g); }",
     8, false, "[...Array(64).keys()]", "0,4,7,9,16,22,30,32"},
    {"overrides and constants",
     "override k = 3; @id(4) override big: i32 = k * 2; const t = array(1, 2, 4, 8);" MAIN
     "var i = 2; o[0] = k; o[1] = big; o[2] = t[i]; }",
     3, false, "null", "3,6,4"},
    {"workgroups and atomics",
     "var<workgroup> w: array<atomic<u32>, 8>; var<workgroup> plain: array<u32, 8>;"
     "@compute @workgroup_size(8) fn main(@builtin(local_invocation_index) i: u32,"
     "@builtin(workgroup_id) g: vec3u, @builtin(num_workgroups) n: vec3u) {"
     "if g.x == 0u { plain[i] = i * 2u; atomicAdd(&w[0], i); atomicMax(&w[1], i);"
     "atomicOr(&w[2], 1u << i); atomicXor(&w[3], 1u); atomicStore(&w[4], 9u); }"
     "workgroupBarrier(); if g.x == 0u { o[i] = i32(plain[7u - i]); } storageBarrier();"
     "if g.x == 0u && i == 0u { o[8] = i32(atomicLoad(&w[0])); o[9] = i32(atomicLoad(&w[1]));"
     "o[10] = i32(atomicLoad(&w[2])); o[11] = i32(atomicLoad(&w[3])); o[12] = i32(n.x);"
     "o[13] = i32(atomicExchange(&w[4], 1u)); let x = atomicCompareExchangeWeak(&w[4], 1u, 5u);"
     "o[14] = i32(x.old_value) + 10 * i32(x.exchanged); o[15] = i32(atomicSub(&w[4], 1u));"
     "o[16] = i32(atomicMin(&w[4], 2u)); o[17] = i32(atomicAnd(&w[4], 3u)); o[18] = "
     "i32(atomicLoad(&w[4])); } }",
     19, false, "null", "14,12,10,8,6,4,2,0,28,7,255,0,1,9,11,5,4,2,2"},
    {0}};

typedef struct Drawing {
    const char *name, *code, *with, *want;
} Drawing;

#define COVER                                                                                      \
    "@vertex fn v(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {"                    \
    "let p = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3)); return vec4f(p[i], 0.5, 1); }"
#define TEXELS "source(2, 2, [255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255])"

static const Drawing drawings[] = {
    {"the position and discard",
     COVER "@fragment fn f(@builtin(position) p: vec4f) -> @location(0) vec4f {"
           "if p.x > 2 { discard; } return vec4f(p.x / 4, p.y / 4, p.z, p.w); }",
     "{at: [[0, 0], [1, 3], [3, 1]]}", "32,32,128,255 96,223,128,255 0,0,0,0"},
    {"values between the stages",
     "struct V { @builtin(position) p: vec4f, @location(0) uv: vec2f,"
     "@location(1) @interpolate(flat) n: u32 }"
     "@vertex fn v(@builtin(vertex_index) i: u32) -> V {"
     "let p = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));"
     "return V(vec4f(p[i], 0, 1), p[i] * 0.5 + 0.5, i + 7u); }"
     "@fragment fn f(i: V) -> @location(0) vec4f {"
     "return vec4f(i.uv, f32(i.n) / 255, dpdx(i.uv.x) * 2 - dpdy(i.uv.y)); }",
     "{at: [[0, 0], [3, 3]]}", "32,223,7,191 223,32,7,191"},
    {"the front side",
     COVER "@fragment fn f(@builtin(front_facing) front: bool) -> @location(0) vec4f {"
           "return select(vec4f(1, 0, 0, 1), vec4f(0, 1, 0, 1), front); }",
     "{primitive: {frontFace: 'cw'}}", "255,0,0,255"},
    {"attributes of vertices and instances",
     "struct V { @builtin(position) p: vec4f, @location(0) c: vec4f }"
     "@vertex fn v(@location(0) p: vec2f, @location(1) c: vec4f, @location(2) shift: f32,"
     "@builtin(instance_index) n: u32) -> V {"
     "return V(vec4f(p.x + shift, p.y, 0, 1), vec4f(c.rgb, f32(n + 1u) / 2)); }"
     "@fragment fn f(i: V) -> @location(0) vec4f { return i.c; }",
     "{count: 6, instances: 2, at: [[1, 1], [2, 2]], buffers: ["
     "{arrayStride: 12, attributes: [{shaderLocation: 0, offset: 0, format: 'float32x2'},"
     "{shaderLocation: 1, offset: 8, format: 'unorm8x4'}]},"
     "{arrayStride: 4, stepMode: 'instance', attributes: "
     "[{shaderLocation: 2, offset: 0, format: 'float32'}]}],"
     "vertices: [new Uint8Array(new Uint32Array([-1, -1, 0, -1, -1, 1, -1, 1, 0, -1, 0, 1]"
     ".flatMap((v, i) => i % 2 ? [new Uint32Array(new Float32Array([v]).buffer)[0], 0xff3366cc] :"
     "[new Uint32Array(new Float32Array([v]).buffer)[0]])).buffer), new Float32Array([0, 1])]}",
     "204,102,51,128 204,102,51,255"},
    {"depth written by the shader",
     COVER "struct O { @location(0) c: vec4f, @builtin(frag_depth) d: f32 }"
           "@fragment fn f(@builtin(position) p: vec4f) -> O {"
           "return O(vec4f(1), p.x / 4); }",
     "{depth: 0.5, at: [[0, 0], [2, 0]]}", "255,255,255,255 0,0,0,0"},
    {"texels by number and through a sampler",
     COVER "@group(0) @binding(0) var t: texture_2d<f32>; @group(0) @binding(1) var s: sampler;"
           "@fragment fn f(@builtin(position) p: vec4f) -> @location(0) vec4f {"
           "if p.y < 2 { return textureLoad(t, vec2u(p.xy) / 2u, 0); }"
           "let size = textureDimensions(t); return textureSample(t, s, p.xy / 4 + "
           "vec2f(size) - 2); }",
     "{group: () => [{binding: 0, resource: " TEXELS ".createView()}, {binding: 1, resource: "
     "d.createSampler({addressModeU: 'repeat'})}], at: [[1, 0], [3, 0], [0, 3], [3, 3]]}",
     "255,0,0,255 0,255,0,255 0,0,255,255 255,255,255,255"},
    {"a uniform and a storage buffer",
     COVER "@group(0) @binding(0) var<uniform> c: vec4f;"
           "@group(0) @binding(1) var<storage, read> n: array<f32>;"
           "@fragment fn f() -> @location(0) vec4f { return c * n[arrayLength(&n) - 1u]; }",
     "{group: () => [[new Float32Array([1, 0.5, 0.25, 1]), 64], [new Float32Array([9, 0.5]), "
     "128]].map(([v, usage], binding) => { const b = d.createBuffer({size: v.byteLength, usage: "
     "usage | 8}); d.queue.writeBuffer(b, 0, v); return {binding, resource: {buffer: b}}; })}",
     "128,64,32,128"},
    {0}};

/**
 * Shaders that compute give the numbers that the language says.
 * @param p (Page*)
 * @return (void)
 */
static void test_sums(Page* p) {
    for (const Case* c = sums; c->name; c++) {
        Buf js = {0};
        buf_printf(&js, "compute(`%s`, %d, %d, %s)", c->code, c->n, c->floats, c->input);
        buf_putc(&js, 0);
        const Str got = wait_for(p, js.p);
        if (!str_eq(got, str_c(c->want)))
            printf("%s:\n", c->name);
        CHECK_STR(got, str_c(c->want));
        buf_free(&js);
    }
}

/**
 * Shaders that draw give the pixels that the language says.
 * @param p (Page*)
 * @return (void)
 */
static void test_drawings(Page* p) {
    for (const Drawing* c = drawings; c->name; c++) {
        Buf js = {0};
        buf_printf(&js, "draw(`%s`, %s)", c->code, c->with);
        buf_putc(&js, 0);
        const Str got = wait_for(p, js.p);
        if (!str_eq(got, str_c(c->want)))
            printf("%s:\n", c->name);
        CHECK_STR(got, str_c(c->want));
        buf_free(&js);
    }
}

/**
 * A frame of a canvas and one of a video arrive in a texture as they are; a video without a picture
 * is refused.
 * @param p (Page*)
 * @return (void)
 */
static void test_frames(Page* p) {
    CHECK_STR(wait_for(p, "(async () => { const c = document.createElement('canvas'); c.width = "
                          "c.height = 2; const g = c.getContext('2d'); g.fillStyle = '#f00';"
                          "g.fillRect(0, 0, 2, 1); g.fillStyle = '#00f'; g.fillRect(0, 1, 2, 1);"
                          "const a = await taken(c, 2, 2), b = await taken(c, 2, 2, true);"
                          "return [a.slice(0, 4), a.slice(8, 12), b.slice(0, 4)].join(' ') })()"),
              S("255,0,0,255 0,0,255,255 0,0,255,255"));
    CHECK_STR(wait_for(p, "taken(document.createElement('video'), 2, 2)"
                          ".catch(e => e.name)"),
              S("InvalidStateError"));
    CHECK_STR(wait_for(p, "(async () => { const v = document.createElement('video'); v.muted = "
                          "true; await new Promise((r, no) => { v.oncanplaythrough = r; v.onerror "
                          "= no; v.src = '/v.mp4'; }); const g = document.createElement('canvas')"
                          ".getContext('2d'); g.canvas.width = v.videoWidth; g.canvas.height = "
                          "v.videoHeight; g.drawImage(v, 0, 0); const y = g.getImageData(0, 0, "
                          "v.videoWidth, v.videoHeight).data, x = await taken(v, v.videoWidth, "
                          "v.videoHeight); return [v.videoWidth, v.videoHeight, x.length == "
                          "y.length, x.every((c, i) => c == y[i]), x.some(c => c > 0 && c < 255)]"
                          ".join() })()"),
              S("320,240,true,true,true"));
}

/**
 * A picture of a page that was drawn once on a canvas has it, without any frame in between.
 * @param p (Page*)
 * @return (void)
 */
static void test_still(Page* p) {
    CHECK_STR(wait_for(p, "(async () => { await start(); const c = document.body.appendChild("
                          "document.createElement('canvas')); c.width = c.height = 64;"
                          "const g = c.getContext('webgpu'); g.configure({device: d, format: "
                          "navigator.gpu.getPreferredCanvasFormat()}); self.fill = color => {"
                          "const e = d.createCommandEncoder(); e.beginRenderPass("
                          "{colorAttachments: [{view: g.getCurrentTexture().createView(),"
                          "clearValue: color, loadOp: 'clear', storeOp: 'store'}]}).end();"
                          "d.queue.submit([e.finish()]); }; fill([1, 0, 0, 1]); return 'drawn' "
                          "})()"),
              S("drawn"));
    Surface* s = surface_new(400, 300);
    page_paint(p, s);
    CHECK(s->px[10 * s->stride + 10] == 0xFFFF0000u);
    ev(p, "fill([0, 1, 0, 1])");
    page_paint_part(p, (Rect){0, 0, 400, 300}, 1, s);
    CHECK(s->px[10 * s->stride + 10] == 0xFF00FF00u);
    surface_free(s);
}

/**
 * Run all tests.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    use_program(argv[0], "browser-child");
    Buf video = {0};
    make_file(&video, MAKE_MP4, 50);
    srv_binary = buf_str(&video);
    srv_start(routes);
    media_set_platform(&fake);
    media_set_silent(true);
    fake_native = &fake_native;
    web_use_webgpu(true);
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    Page* p    = open_lab(b, "localhost");
    test_sums(p);
    test_drawings(p);
    test_frames(p);
    test_still(p);
    page_free(p);
    browser_free(b);
    buf_free(&video);
    TEST_DONE();
}
