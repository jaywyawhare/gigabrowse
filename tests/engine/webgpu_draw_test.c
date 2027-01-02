#include "webgpu_chips.h"
#include "sandbox.h"
#include "../sandbox/children.h"

#define LAB                                                                                        \
    "<body><script>"                                                                               \
    "let d, out = '';"                                                                             \
    "const say = f => { out = ''; f().then(x => out = String(x), e => out = 'threw ' + e) };"      \
    "async function start() { if (d) return; const a = await navigator.gpu.requestAdapter();"      \
    "d = await a.requestDevice({requiredFeatures: ['texture-compression-bc']}); }"                 \
    "const COVER = '@vertex fn v(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {'"    \
    "+ 'let p = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3));'"                                \
    "+ 'return vec4f(p[i], 0.5, 1); }';"                                                           \
    "const RED = '@fragment fn f() -> @location(0) vec4f { return vec4f(1, 0, 0, 1); }';"          \
    "function target(more) { return d.createTexture(Object.assign({size: [4, 4],"                  \
    "format: 'rgba8unorm', usage: 21}, more)); }"                                                  \
    "function made(code, more) { const m = d.createShaderModule({code});"                          \
    "const desc = Object.assign({layout: 'auto', vertex: {module: m}, fragment: {module: m,"       \
    "targets: [{format: 'rgba8unorm'}]}}, more); return d.createRenderPipeline(desc); }"           \
    "function into(e, t, more) { return e.beginRenderPass(Object.assign({colorAttachments:"        \
    "[{view: t.createView(), loadOp: 'clear', storeOp: 'store'}]}, more)); }"                      \
    "function bound(p, list) { return d.createBindGroup({layout: p.getBindGroupLayout(0),"         \
    "entries: list.map((resource, binding) => ({binding, resource}))}); }"                         \
    "function buffer(data, usage) { const b = d.createBuffer({size: (data.byteLength + 3) & ~3,"   \
    "usage: usage | 8}); d.queue.writeBuffer(b, 0, data); return b; }"                             \
    "async function bytes(e, b, n) { const r = d.createBuffer({size: n, usage: 9});"               \
    "e.copyBufferToBuffer(b, 0, r, 0, n); d.queue.submit([e.finish()]); await r.mapAsync(1);"      \
    "return r.getMappedRange().slice(0); }"                                                        \
    "async function pixels(e, t, at, layer = 0) { const r = d.createBuffer({size: 1024,"           \
    "usage: 9}); e.copyTextureToBuffer({texture: t, origin: [0, 0, layer]}, {buffer: r,"           \
    "bytesPerRow: 256}, [4, 4]); d.queue.submit([e.finish()]); await r.mapAsync(1);"               \
    "const x = new Uint8Array(r.getMappedRange()); return at.map(([i, j]) =>"                      \
    "x.slice(j * 256 + i * 4, j * 256 + i * 4 + 4).join()).join(' '); }"                           \
    "async function checked(f) { await start(); d.pushErrorScope('validation'); const got ="       \
    "await f(); const wrong = await d.popErrorScope(); if (wrong) throw wrong.message;"            \
    "return got; }"                                                                                \
    "</script>"

static const Route routes[] = {{"/", "text/html", LAB, 0, 0, NULL, 0}, {0}};

typedef struct Case {
    const char *name, *js, *want;
} Case;

static const Case cases[] = {
    {"what a pass discards is zero",
     "const t = target(), z = d.createTexture({size: [4, 4], format: 'depth32float', usage: 17}),"
     "e = d.createCommandEncoder(), over = (load, store) => e.beginRenderPass({colorAttachments:"
     "[{view: t.createView(), loadOp: load, clearValue: [1, 1, 1, 1], storeOp: store}],"
     "depthStencilAttachment: {view: z.createView(), depthClearValue: 0.5, depthLoadOp: load,"
     "depthStoreOp: store}}).end(); over('clear', 'store'); over('load', 'discard');"
     "const r = d.createBuffer({size: 1024, usage: 9}); e.copyTextureToBuffer({texture: z},"
     "{buffer: r, bytesPerRow: 256}, [4, 4]); const color = await pixels(e, t, [[1, 1]]);"
     "await r.mapAsync(1); return color + ' ' + new Float32Array(r.getMappedRange())[65];",
     "0,0,0,0 0"},
    {"queries count what passes",
     "const t = target(), p = made(COVER + RED), q = d.createQuerySet({type: 'occlusion', count: "
     "3}),"
     "to = d.createBuffer({size: 24, usage: 516}), e = d.createCommandEncoder(),"
     "c = into(e, t, {occlusionQuerySet: q}); c.setPipeline(p); c.beginOcclusionQuery(0);"
     "c.draw(3); c.endOcclusionQuery(); c.setScissorRect(0, 0, 0, 0); c.beginOcclusionQuery(2);"
     "c.draw(3); c.endOcclusionQuery(); c.end(); e.resolveQuerySet(q, 0, 3, to, 0);"
     "const x = new BigUint64Array(await bytes(e, to, 24)); return [x[0] > 0n, x[1] == 0n,"
     "x[2] == 0n].join();",
     "true,true,true"},
    {"several samples become one",
     "const t = target(), many = target({sampleCount: 4, usage: 16}),"
     "p = made(COVER.replace('vec2f(3, -1), vec2f(-1, 3)', 'vec2f(1, -1), vec2f(-1, 1)') + RED,"
     "{multisample: {count: 4}}), e = d.createCommandEncoder(), c = e.beginRenderPass("
     "{colorAttachments: [{view: many.createView(), resolveTarget: t.createView(),"
     "loadOp: 'clear', storeOp: 'discard'}]}); c.setPipeline(p); c.draw(3); c.end();"
     "const got = (await pixels(e, t, [[0, 3], [3, 0], [1, 1]])).split(' ').map(s => "
     "+s.split(',')[0]);"
     "return [got[0], got[1], got[2] > 0 && got[2] < 255].join();",
     "255,0,true"},
    {"colors are blended with a constant and masked",
     "const t = target(), p = made(COVER + '@fragment fn f() -> @location(0) vec4f {"
     "return vec4f(1, 1, 1, 1); }', {fragment: {module: d.createShaderModule({code:"
     "'@fragment fn f() -> @location(0) vec4f { return vec4f(1, 1, 1, 1); }'}), targets: [{format:"
     "'rgba8unorm', writeMask: 7, blend: {color: {srcFactor: 'constant', dstFactor: 'one'},"
     "alpha: {}}}]}}), e = d.createCommandEncoder(), c = e.beginRenderPass({colorAttachments:"
     "[{view: t.createView(), loadOp: 'clear', storeOp: 'store', clearValue: [0, 0.2, 0, 0.4]}]});"
     "c.setPipeline(p); c.setBlendConstant([0.4, 0.2, 1, 1]); c.draw(3); c.end();"
     "return await pixels(e, t, [[1, 1]]);",
     "102,102,255,102"},
    {"the stencil lets through where it was written",
     "const t = target(), s = d.createTexture({size: [4, 4], format: 'depth24plus-stencil8',"
     "usage: 16}), state = (compare, passOp) => ({depthStencil: {format: 'depth24plus-stencil8',"
     "depthWriteEnabled: false, depthCompare: 'always', stencilFront: {compare, passOp}}}),"
     "write = made(COVER + '@fragment fn f() -> @location(0) vec4f { return vec4f(0, 0, 1, 1); }',"
     "state('always', 'replace')), test = made(COVER + RED, state('equal', 'keep')),"
     "e = d.createCommandEncoder(), c = into(e, t, {depthStencilAttachment: {view: s.createView(),"
     "depthClearValue: 1, depthLoadOp: 'clear', depthStoreOp: 'store', stencilLoadOp: 'clear',"
     "stencilStoreOp: 'store'}}); c.setPipeline(write); c.setStencilReference(5);"
     "c.setScissorRect(0, 0, 2, 4); c.draw(3); c.setScissorRect(0, 0, 4, 4); c.setPipeline(test);"
     "c.draw(3); c.end(); return await pixels(e, t, [[1, 1], [2, 1]]);",
     "255,0,0,255 0,0,0,0"},
    {"the viewport says where, the way up included",
     "const t = target(), p = made(COVER + RED), e = d.createCommandEncoder(), c = into(e, t);"
     "c.setPipeline(p); c.setViewport(2, 0, 2, 2, 0, 1); c.draw(3); c.setViewport(0, 0, 0, 0, 0, "
     "1);"
     "c.draw(3); c.end(); return await pixels(e, t, [[2, 0], [3, 1], [1, 0], [2, 2]]);",
     "255,0,0,255 255,0,0,255 0,0,0,0 0,0,0,0"},
    {"back faces are left out, and strips begin anew",
     "const t = target(), code = '@vertex fn v(@location(0) p: vec2f) -> @builtin(position) vec4f"
     "{ return vec4f(p, 0, 1); }' + RED, m = d.createShaderModule({code}), vertex = {module: m,"
     "buffers: [{arrayStride: 8, attributes: [{shaderLocation: 0, offset: 0, format:"
     "'float32x2'}]}]}, p = made(code, {vertex, primitive: {topology: 'triangle-strip',"
     "stripIndexFormat: 'uint16', cullMode: 'back'}}), v = buffer(new Float32Array([-1, -1, 0, -1,"
     "-1, 1, 1, -1, 1, 1, 0, 1]), 32), i = buffer(new Uint16Array([0, 1, 2, 65535, 3, 4, 5, 0]),"
     "16), e = d.createCommandEncoder(), c = into(e, t); c.setPipeline(p); c.setVertexBuffer(0, v);"
     "c.setIndexBuffer(i, 'uint16'); c.drawIndexed(7); c.end();"
     "return await pixels(e, t, [[0, 2], [3, 1], [1, 0]]);",
     "255,0,0,255 255,0,0,255 0,0,0,0"},
    {"compressed texels",
     "const t = target(), s = d.createTexture({size: [4, 4], format: 'bc1-rgba-unorm', usage: 6});"
     "d.queue.writeTexture({texture: s}, new Uint8Array([0, 248, 0, 248, 0, 0, 0, 0]),"
     "{bytesPerRow: 8}, [4, 4]); const p = made(COVER + '@group(0) @binding(0) var t:"
     "texture_2d<f32>; @fragment fn f(@builtin(position) p: vec4f) -> @location(0) vec4f {"
     "return textureLoad(t, vec2u(p.xy), 0); }'), e = d.createCommandEncoder(), c = into(e, t);"
     "c.setPipeline(p); c.setBindGroup(0, bound(p, [s.createView()])); c.draw(3); c.end();"
     "return await pixels(e, t, [[0, 0], [3, 3]]);",
     "255,0,0,255 255,0,0,255"},
    {"layers, faces, levels and slices",
     "const t = target(), make = more => d.createTexture(Object.assign({format: 'rgba8unorm',"
     "usage: 7}, more)), a = make({size: [2, 2, 6], mipLevelCount: 2}), v = make({size: [2, 2, 2],"
     "dimension: '3d'}), one = (r, g, b) => new Uint8Array([r, g, b, 255]);"
     "d.queue.writeTexture({texture: a, origin: [0, 0, 4]}, new Uint8Array(16).fill(255),"
     "{bytesPerRow: 8}, [2, 2]); d.queue.writeTexture({texture: a, mipLevel: 1, origin: [0, 0, 1]},"
     "one(0, 255, 0), {}, [1, 1]); d.queue.writeTexture({texture: v, origin: [1, 1, 1]},"
     "one(0, 0, 255), {}, [1, 1]); const p = made(COVER + '@group(0) @binding(0) var a:"
     "texture_2d_array<f32>; @group(0) @binding(1) var c: texture_cube<f32>; @group(0) @binding(2)"
     "var w: texture_3d<f32>; @group(0) @binding(3) var s: sampler; @fragment fn f("
     "@builtin(position) p: vec4f) -> @location(0) vec4f { let one = textureSampleLevel(a, s,"
     "vec2f(0.5), 1, 1.0); let two = textureSample(c, s, vec3f(0, 0, 1)); let three ="
     "textureLoad(w, vec3u(1), 0); if p.x < 1 { return one; } if p.x < 2 { return two; }"
     "return three; }'), e = d.createCommandEncoder(), c = into(e, t); c.setPipeline(p);"
     "c.setBindGroup(0, bound(p, [a.createView({dimension: '2d-array'}),"
     "a.createView({dimension: 'cube'}), v.createView(), d.createSampler()])); c.draw(3); c.end();"
     "return await pixels(e, t, [[0, 0], [1, 0], [2, 0]]);",
     "0,255,0,255 255,255,255,255 0,0,255,255"},
    {"depth textures are compared",
     "const t = target(), z = d.createTexture({size: [4, 4], format: 'depth32float', usage: 20}),"
     "e = d.createCommandEncoder(); e.beginRenderPass({colorAttachments: [], "
     "depthStencilAttachment:"
     "{view: z.createView(), depthClearValue: 0.5, depthLoadOp: 'clear', depthStoreOp: 'store'}})"
     ".end(); const p = made(COVER + '@group(0) @binding(0) var z: texture_depth_2d;"
     "@group(0) @binding(1) var s: sampler_comparison; @fragment fn f() -> @location(0) vec4f {"
     "return vec4f(textureSampleCompare(z, s, vec2f(0.5), 0.3), textureSampleCompare(z, s,"
     "vec2f(0.5), 0.7), 0, 1); }'), c = into(e, t); c.setPipeline(p); c.setBindGroup(0, bound(p,"
     "[z.createView(), d.createSampler({compare: 'less'})])); c.draw(3); c.end();"
     "return await pixels(e, t, [[1, 1]]);",
     "255,0,0,255"},
    {"programs write textures, and textures are copied",
     "const make = () => d.createTexture({size: [4, 4], format: 'rgba8unorm', usage: 11}),"
     "a = make(), b = make(), p = d.createComputePipeline({layout: 'auto', compute: {module:"
     "d.createShaderModule({code: '@group(0) @binding(0) var o: texture_storage_2d<rgba8unorm,"
     "write>; @compute @workgroup_size(4, 4) fn main(@builtin(global_invocation_id) i: vec3u) {"
     "textureStore(o, i.xy, vec4f(f32(i.x) / 255, f32(i.y) / 255, 1, 1));"
     "textureStore(o, vec2u(900, 900), vec4f(1)); }'})}}), e = d.createCommandEncoder(),"
     "c = e.beginComputePass(); c.setPipeline(p); c.setBindGroup(0, bound(p, [a.createView()]));"
     "c.dispatchWorkgroups(1); c.end(); e.copyTextureToTexture({texture: a}, {texture: b}, [4, 4]);"
     "return await pixels(e, b, [[0, 0], [3, 2]]);",
     "0,0,255,255 3,2,255,255"},
    {"parts of buffers are bound at offsets and made zero",
     "const p = d.createComputePipeline({layout: d.createPipelineLayout({bindGroupLayouts: ["
     "d.createBindGroupLayout({entries: [{binding: 0, visibility: 4, buffer: {type: 'storage',"
     "hasDynamicOffset: true}}]})]}), compute: {module: d.createShaderModule({code: '@group(0)"
     "@binding(0) var<storage, read_write> x: array<u32>; @compute @workgroup_size(1) fn main() {"
     "x[0] = arrayLength(&x); x[100000] = 7u; }'})}}), b = d.createBuffer({size: 1024, usage: "
     "140}),"
     "g = d.createBindGroup({layout: p.getBindGroupLayout(0), entries: [{binding: 0, resource:"
     "{buffer: b, size: 16}}]}); d.queue.writeBuffer(b, 0, new Uint32Array(256).fill(9));"
     "const e = d.createCommandEncoder(); e.clearBuffer(b, 0, 8); const c = e.beginComputePass();"
     "c.setPipeline(p); c.setBindGroup(0, g, [512]); c.dispatchWorkgroups(1); c.end();"
     "const x = new Uint32Array(await bytes(e, b, 1024)); return [x[0], x[2], x[128], x[131],"
     "x[132]].join();",
     "0,9,4,7,9"},
    {"indirect draws of too much or of what is not there draw nothing",
     "const t = target(), p = made(COVER + RED), i = buffer(new Uint16Array([0, 1, 2, 0]), 16),"
     "n = buffer(new Uint32Array([3, 4294967295, 0, 0, 3, 1, 2000000, 0, 0, 3, 1, 0, 0, 0]), 256),"
     "e = d.createCommandEncoder(), c = into(e, t); c.setPipeline(p); c.setIndexBuffer(i, "
     "'uint16');"
     "c.drawIndirect(n, 0); c.drawIndexedIndirect(n, 16); c.end();"
     "const none = await pixels(e, t, [[1, 1]]), f = d.createCommandEncoder(), k = into(f, t);"
     "k.setPipeline(p); k.setIndexBuffer(i, 'uint16'); k.drawIndexedIndirect(n, 36); k.end();"
     "return none + ' ' + await pixels(f, t, [[1, 1]]);",
     "0,0,0,0 255,0,0,255"},
    {"vertex numbers of many kinds",
     "const t = target(), code = '@vertex fn v(@builtin(vertex_index) i: u32, @location(0) a: "
     "vec2f,"
     "@location(1) b: vec2i, @location(2) c: vec2f, @location(3) x: vec4f, @location(4) y: vec4f) "
     "->"
     "V { let p = array(vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3)); return V(vec4f(p[i], 0, 1),"
     "vec4f(a.x, f32(b.x + b.y) / 255, c.y + x.z, y.x)); } struct V { @builtin(position) p: vec4f,"
     "@location(0) c: vec4f } @fragment fn f(i: V) -> @location(0) vec4f { return i.c; }',"
     "formats = ['unorm8x2', 'sint16x2', 'float16x2', 'unorm10-10-10-2', 'unorm8x4-bgra'],"
     "sizes = [4, 4, 4, 4, 4], buffers = formats.map((format, k) => ({arrayStride: sizes[k],"
     "stepMode: 'instance', attributes: [{shaderLocation: k, offset: 0, format}]})),"
     "m = d.createShaderModule({code}), p = made(code, {vertex: {module: m, buffers}}),"
     "data = [new Uint8Array([51, 0, 0, 0]), new Int16Array([100, 2]), new Uint16Array([0, "
     "0x3400]),"
     "new Uint32Array([1023 << 20]), new Uint8Array([0, 0, 153, 0])], e = d.createCommandEncoder(),"
     "c = into(e, t); c.setPipeline(p); data.forEach((x, k) => c.setVertexBuffer(k, buffer(x, "
     "32)));"
     "c.draw(3); c.end(); return await pixels(e, t, [[1, 1]]);",
     "51,102,255,153"},
    {"a canvas of floating numbers is seen",
     "const o = new OffscreenCanvas(4, 4), x = o.getContext('webgpu'); x.configure({device: d,"
     "format: 'rgba16float'}); const e = d.createCommandEncoder(); e.beginRenderPass("
     "{colorAttachments: [{view: x.getCurrentTexture().createView(), loadOp: 'clear',"
     "storeOp: 'store', clearValue: [2, 0.2, 0, 1]}]}).end(); d.queue.submit([e.finish()]);"
     "const g = document.createElement('canvas').getContext('2d'); g.drawImage(o, 0, 0);"
     "return g.getImageData(1, 1, 1, 1).data.join();",
     "255,51,0,255"},
    {NULL}};

/**
 * Each part of drawing gives what the standard says, on every chip.
 * @param p (Page*)
 * @return (void)
 */
static void test_cases(Page* p) {
    for (const Case* c = cases; c->name; c++) {
        Buf js = {0};
        buf_printf(&js, "checked(async () => { %s })", c->js);
        buf_putc(&js, 0);
        const Str got = wait_for(p, js.p);
        if (!str_eq(got, str_c(c->want)))
            printf("%s:\n", c->name);
        CHECK_STR(got, str_c(c->want));
        buf_free(&js);
    }
}

/**
 * A page that runs in a process of its own reaches the chip by way of the browser.
 * @param b (Browser*)
 * @return (void)
 */
static void test_apart(Browser* b) {
    browser_use_processes(b, true);
    Page* p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p, "checked(async () => { const t = target(), e = "
                          "d.createCommandEncoder(), c = into(e, t); c.setPipeline(made(COVER + "
                          "RED)); c.draw(3); c.end(); return await pixels(e, t, [[1, 1]]); })"),
              S("255,0,0,255"));
    CHECK(page_is_far(p));
    page_free(p);
}

/**
 * Run all tests.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    use_program(argv[0], "browser-child");
    srv_start(routes);
    web_use_webgpu(true);
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    if (has_chip(b)) {
        Page* p = open_lab(b, "localhost");
        test_cases(p);
        page_free(p);
        test_apart(b);
    }
    browser_free(b);
    TEST_DONE();
}
