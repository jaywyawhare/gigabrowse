#include "webgpu_chips.h"
#include "sandbox.h"
#include "../sandbox/children.h"
#include "../media/make.h"
#include "../media/standin.h"
#include "webgpu_cases.h"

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
    if (!has_chip(b)) {
        browser_free(b);
        buf_free(&video);
        TEST_DONE();
    }
    Page* p = open_lab(b, "localhost");
    test_sums(p);
    test_drawings(p);
    test_frames(p);
    test_still(p);
    page_free(p);
    browser_free(b);
    buf_free(&video);
    TEST_DONE();
}
