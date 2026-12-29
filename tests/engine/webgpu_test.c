#include "webgpu_lab.h"
#include "image.h"
#include "sandbox.h"
#include "../sandbox/children.h"
#include <libproc.h>
#include <signal.h>

#define LAB                                                                                        \
    "<body style='margin:0'><canvas id=c width=64 height=64></canvas><script>"                     \
    "const canvas = document.getElementById('c'); let d, out = '', errors = '';"                   \
    "const say = f => { out = ''; f().then(x => out = String(x), e => out = 'threw ' + e) };"      \
    "async function start() { if (d) return d; const a = await navigator.gpu.requestAdapter();"    \
    "if (!a) return null; d = await a.requestDevice(); d.lost.then(i => errors += 'lost ' +"       \
    "i.reason); d.onuncapturederror = e => { errors += e.error.constructor.name + ' ' };"          \
    "return d; }"                                                                                  \
    "async function run(code, groups = [4], before) { await start();"                              \
    "const u = GPUBufferUsage, b = d.createBuffer({size: 64, usage: u.STORAGE | u.COPY_SRC |"      \
    "u.COPY_DST}), r = d.createBuffer({size: 64, usage: u.MAP_READ | u.COPY_DST});"                \
    "d.queue.writeBuffer(b, 0, new Uint32Array(16).fill(10));"                                     \
    "const p = await d.createComputePipelineAsync({layout: 'auto', compute: {module:"              \
    "d.createShaderModule({code: '@group(0) @binding(0) var<storage, read_write> x: array<u32>;'"  \
    "+ '@compute @workgroup_size(4) fn main(@builtin(global_invocation_id) i: vec3u) {' + code +"  \
    "'}'})}}); const e = d.createCommandEncoder(), c = e.beginComputePass(); c.setPipeline(p);"    \
    "c.setBindGroup(0, d.createBindGroup({layout: p.getBindGroupLayout(0), entries: [{binding: "   \
    "0, resource: b}]})); if (before) c.dispatchWorkgroupsIndirect(before(), 0); else "            \
    "c.dispatchWorkgroups(...groups); c.end(); e.copyBufferToBuffer(b, 0, r, 0, 64);"              \
    "d.queue.submit([e.finish()]); await r.mapAsync(GPUMapMode.READ);"                             \
    "return new Uint32Array(r.getMappedRange()).join(); }"                                         \
    "async function red(x = canvas.getContext('webgpu'), indirect) { await start(); "              \
    "x.configure({device: "                                                                        \
    "d, format: 'bgra8unorm', alphaMode: 'premultiplied'}); const m = d.createShaderModule({code:" \
    "'@vertex fn v(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f { let p = array('"   \
    "+ 'vec2f(-1, -1), vec2f(3, -1), vec2f(-1, 3)); return vec4f(p[i], 0, 1); }'"                  \
    "+ '@fragment fn f(@builtin(position) p: vec4f) -> @location(0) vec4f { if p.y > 32 {'"        \
    "+ 'discard; } return vec4f(1, 0, 0, 1); }'}); const p = d.createRenderPipeline({layout: "     \
    "'auto', vertex: {module: m}, fragment: {module: m, targets: [{format: 'bgra8unorm'}]}});"     \
    "const e = d.createCommandEncoder(), c = e.beginRenderPass({colorAttachments: [{view: "        \
    "x.getCurrentTexture(), loadOp: 'clear', storeOp: 'store', clearValue: [0, 0, 1, 1]}]});"      \
    "c.setPipeline(p); if (indirect) { const n = d.createBuffer({size: 16, usage: 264});"          \
    "d.queue.writeBuffer(n, 0, new Uint32Array([3, 1, 0, 0])); c.drawIndirect(n, 0); }"            \
    "else c.draw(3); c.end(); d.queue.submit([e.finish()]); }"                                     \
    "</script>"

static const Route routes[] = {{"/", "text/html", LAB, 0, 0, NULL, 0}, {0}};

/**
 * Count the processes for the chip that this one has started.
 * @param kill_them (bool)
 * @return (int)
 */
static int chips(bool kill_them) {
    pid_t all[64];
    int found   = 0;
    const int n = proc_listchildpids(getpid(), all, sizeof all);
    for (int i = 0; i < n; i++) {
        char path[PROC_PIDPATHINFO_MAXSIZE] = "";
        proc_pidpath(all[i], path, sizeof path);
        if (!strstr(path, "browser-child-gpu"))
            continue;
        found++;
        if (kill_them)
            kill(all[i], SIGKILL);
    }
    return found;
}

/**
 * Return how much memory the processes for the chip have.
 * @return (u64)
 */
static u64 footprint(void) {
    pid_t all[64];
    u64 sum     = 0;
    const int n = proc_listchildpids(getpid(), all, sizeof all);
    for (int i = 0; i < n; i++) {
        struct rusage_info_v2 r             = {0};
        char path[PROC_PIDPATHINFO_MAXSIZE] = "";
        proc_pidpath(all[i], path, sizeof path);
        if (strstr(path, "browser-child-gpu") &&
            !proc_pid_rusage(all[i], RUSAGE_INFO_V2, (rusage_info_t*)&r))
            sum += r.ri_phys_footprint;
    }
    return sum;
}

/**
 * Nothing of it is there unless it was asked for, and never on pages that are not safe.
 * @param b (Browser*)
 * @return (void)
 */
static void test_off(Browser* b) {
    static const char ask[] = "[typeof navigator.gpu, 'gpu' in navigator, typeof GPUDevice, typeof "
                              "WGSLLanguageFeatures, typeof VideoFrame, "
                              "canvas.getContext('webgpu')].join()";
    Page* p                 = open_lab(b, "localhost");
    CHECK_STR(ev(p, ask), S("undefined,false,undefined,undefined,function,"));
    page_free(p);
    web_use_webgpu(true);
    p = open_lab(b, "localhost");
    CHECK_STR(ev(p, "[typeof navigator.gpu, typeof GPUDevice, GPUBufferUsage.STORAGE].join()"),
              S("object,function,128"));
    page_free(p);
}

/**
 * Numbers come back from the chip, and those of an indirect dispatch are looked at.
 * @param b (Browser*)
 * @return (void)
 */
static void test_compute(Browser* b) {
    Page* p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p, "run('x[i.x] = x[i.x] * 2u + i.x;')"),
              S("20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35"));
    CHECK_STR(wait_for(p, "run('x[i.x + 100u] = 7u;')"),
              S("10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,7"));
#define NUMBERS                                                                                    \
    "() => { const n = d.createBuffer({size: 12, usage: GPUBufferUsage.INDIRECT | "                \
    "GPUBufferUsage.COPY_DST}); d.queue.writeBuffer(n, 0, new Uint32Array(["
    CHECK_STR(wait_for(p, "run('x[i.x] = i.x;', 0, " NUMBERS "2, 1, 1])); return n; })"),
              S("0,1,2,3,4,5,6,7,10,10,10,10,10,10,10,10"));
    CHECK_STR(wait_for(p, "run('x[i.x] = i.x;', 0, " NUMBERS "4294967295, 1, 1])); return n; })"),
              S("10,10,10,10,10,10,10,10,10,10,10,10,10,10,10,10"));
    CHECK_STR(wait_for(p, "run('while x[0] != 99u { x[1] = 3u; } x[2] = 4u;', [1]).then(t => "
                          "t.split(',').slice(1, 3).join())"),
              S("3,4"));
    CHECK_STR(ev(p, "errors"), S(""));
    page_free(p);
}

/**
 * What is drawn is on the page after the next frame, and other canvases can take it.
 * @param b (Browser*)
 * @return (void)
 */
static void test_picture(Browser* b) {
    Page* p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p, "red().then(() => { const c = document.createElement('canvas')"
                          ".getContext('2d'); c.drawImage(canvas, 0, 0); return [c.getImageData("
                          "5, 5, 1, 1).data.join(), c.getImageData(5, 50, 1, 1).data.join()]"
                          ".join(' ') })"),
              S("255,0,0,255 0,0,255,255"));
    CHECK_STR(wait_for(p,
                       "(async () => { const o = new OffscreenCanvas(64, 64); await red("
                       "o.getContext('webgpu'), true); const c = document.createElement('canvas')"
                       ".getContext('2d'); c.drawImage(o, 0, 0); return c.getImageData(5, 5, 1, "
                       "1).data.join() })()"),
              S("255,0,0,255"));
    CHECK_STR(wait_for(p, "red()"), S("undefined"));
    Surface* s = surface_new(400, 300);
    u32 top = 0, bottom = 0;
    for (int i = 0; i < 200 && top != 0xFFFF0000u; i++) {
        page_step(p, 50);
        page_paint(p, s);
        top    = s->px[10 * s->stride + 10];
        bottom = s->px[50 * s->stride + 10];
        usleep(5000);
    }
    CHECK(top == 0xFFFF0000u && bottom == 0xFF0000FFu);
    surface_free(s);
    CHECK_STR(wait_for(p, "(async () => { const o = new OffscreenCanvas(64, 64); await red("
                          "o.getContext('webgpu')); const i = o.transferToImageBitmap(), c = "
                          "document.createElement('canvas').getContext('2d'); c.drawImage(i, 0, 0);"
                          "return c.getImageData(5, 5, 1, 1).data.join() })()"),
              S("255,0,0,255"));
    CHECK_STR(wait_for(p, "new Promise(r => { const w = new Worker(URL.createObjectURL(new Blob(["
                          "'navigator.gpu.requestAdapter().then(a => a.requestDevice()).then(d => "
                          "postMessage(d.constructor.name))']))); w.onmessage = e => r(e.data) })"),
              S("GPUDevice"));
    CHECK_STR(ev(p, "errors"), S(""));
    page_free(p);
}

/**
 * Every Mac says the same: these texts are the whole of what a page learns.
 * @param b (Browser*)
 * @return (void)
 */
static void test_same_for_all(Browser* b) {
    Page* p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p,
                       "navigator.gpu.requestAdapter().then(a => [a.info.vendor, "
                       "a.info.architecture, a.info.device, a.info.description, "
                       "a.limits.maxBufferSize, a.limits.maxTextureDimension2D, "
                       "a.limits.maxComputeInvocationsPerWorkgroup, a.features.size].join('|'))"),
              S("apple|metal-3|||1073741824|16384|1024|13"));
    page_free(p);
}

/**
 * PageHost.discreet: the sites that are to learn little are those below hidden.localhost.
 * @param ud (void*)
 * @param url (Str)
 * @return (bool)
 */
static bool discreet(void* ud, Str url) {
    UNUSED(ud);
    return str_find(url, S("//hidden")) >= 0;
}

/**
 * Pictures of other canvases do not become more exact on their way through the chip.
 * @param b (Browser*)
 * @return (void)
 */
static void test_discreet(Browser* b) {
    static const char ask[] =
        "(async () => { await start(); const c = document.createElement('canvas'), g = "
        "c.getContext('2d'); c.width = c.height = 64; for (let i = 0; i < 64; i++) { g.fillStyle = "
        "`rgb(${i * 3},${255 - i * 2},90)`; g.fillRect(i, 0, 1, 64); } g.font = '40px serif'; "
        "g.fillStyle = '#fff'; g.fillText('Ag', 2, 40); const t = d.createTexture({"
        "size: [64, 64], format: 'rgba8unorm', usage: 19}), r = d.createBuffer({size: 16384, usage:"
        " 9}); d.queue.copyExternalImageToTexture({source: c}, {texture: t}, [64, 64]); const e = "
        "d.createCommandEncoder(); e.copyTextureToBuffer({texture: t}, {buffer: r, bytesPerRow: "
        "256}, [64, 64]); d.queue.submit([e.finish()]); await r.mapAsync(1); const x = new "
        "Uint8Array(r.getMappedRange()), y = g.getImageData(0, 0, 64, 64).data; return x.every((v, "
        "i) => v == y[i]) + ' ' + x.reduce((a, v) => (a * 31 + v) % 1e9, 7) })()";
    Buf said = {0};
    for (int hidden = 0; hidden < 2; hidden++) {
        Page* p = page_new(b, &(PageHost){.discreet = discreet}, 400, 300, 1);
        Buf u   = {0};
        buf_printf(&u, "http://%slocalhost:%d/", hidden ? "hidden." : "", srv_port);
        page_navigate(p, buf_str(&u));
        page_run(p, 10000);
        buf_free(&u);
        const Str got = wait_for(p, ask);
        CHECK(str_starts(got, S("true ")));
        CHECK(!hidden || !str_eq(got, buf_str(&said)));
        buf_puts(&said, got);
        page_free(p);
    }
    buf_free(&said);
}

/**
 * Wrong use is reported where script wants it, and does nothing.
 * @param b (Browser*)
 * @return (void)
 */
static void test_errors(Browser* b) {
    Page* p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p, "start().then(() => { d.pushErrorScope('validation'); d.createBuffer("
                          "{size: 4, usage: 3}); return d.popErrorScope() }).then(e => "
                          "e.constructor.name)"),
              S("GPUValidationError"));
    CHECK_STR(wait_for(p, "(async () => { d.pushErrorScope('validation'); const m = "
                          "d.createShaderModule({code: 'fn a() -> i32 { return 1.5; }'}); await "
                          "d.popErrorScope(); const i = await m.getCompilationInfo(); return "
                          "[i.messages[0].lineNum, i.messages[0].linePos].join() })()"),
              S("1,24"));
    CHECK_STR(wait_for(p, "(async () => { d.pushErrorScope('out-of-memory'); const all = [];"
                          "for (let i = 0; i < 13; i++) all.push(d.createBuffer({size: 2 ** 28, "
                          "usage: 8})); return (await d.popErrorScope()).constructor.name + "
                          "all.length })()"),
              S("GPUOutOfMemoryError13"));
    CHECK_STR(ev(p, "errors"), S(""));
    ev(p, "d.createBuffer({size: 4, usage: 3})");
    CHECK_STR(wait_for(p, "new Promise(r => setTimeout(() => r(errors), 50))"),
              S("GPUValidationError "));
    page_free(p);
}

/**
 * A process that dies loses its devices and nothing else, and the next one works.
 * @param b (Browser*)
 * @return (void)
 */
static void test_loss(Browser* b) {
    Page* p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p, "start().then(x => x.constructor.name)"), S("GPUDevice"));
    CHECK(chips(true) == 1);
    CHECK_STR(wait_for(p, "d.queue.onSubmittedWorkDone().then(() => d.lost).then(i => i.reason)"),
              S("unknown"));
    ev(p, "d = null; errors = ''");
    CHECK_STR(wait_for(p, "run('x[i.x] = 1u;')"), S("1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1"));
    CHECK(chips(false) == 1);
    page_free(p);
    CHECK(chips(false) == 0);
    p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p, "start().then(() => { d.destroy(); d.createBuffer({size: 1, usage: 0}); "
                          "return d.lost }).then(i => i.reason)"),
              S("destroyed"));
    page_free(p);
}

/**
 * Pictures on their way belong to the texture they were asked of: the canvas may have got another
 * size, or script may have destroyed the texture, before they come.
 * @param b (Browser*)
 * @return (void)
 */
static void test_overtaken(Browser* b) {
    static const char kit[] =
        "const frame = () => new Promise(requestAnimationFrame); const seen = () => { const c = "
        "document.createElement('canvas').getContext('2d'); c.canvas.width = canvas.width; "
        "c.drawImage(canvas, 0, 0); return c.getImageData(canvas.width - 1, 5, 1, 1).data.join()"
        "}; async function resize() { for (let i = 0; i < 12; i++) { canvas.width = canvas.height "
        "= 2; await red(); for (let k = 0; k < i % 4; k++) await frame(); canvas.width = 3000; "
        "canvas.height = 2000; await red(); const got = seen(); if (got != '255,0,0,255') return "
        "i + ' ' + got; } return 'good' }"
        "async function destroy() { const x = canvas.getContext('webgpu'); for (let i = 0; i < 12;"
        "i++) { await red(); const t = x.getCurrentTexture(); for (let k = 0; k < i % 4; k++) "
        "await frame(); t.destroy(); seen(); } canvas.width = 64; await red(); return seen() }";
    Page* p = open_lab(b, "localhost");
    ev(p, kit);
    CHECK_STR(wait_for(p, "resize()"), S("good"));
    CHECK_STR(wait_for(p, "destroy()"), S("255,0,0,255"));
    CHECK_STR(wait_for(p,
                       "(async () => { let n = 0; await red(); Object.defineProperty("
                       "Object.prototype, 'then', {configurable: true, get() { if (this "
                       "instanceof GPUComputePipeline) { n++; canvas.width = 900 + n; "
                       "canvas.getContext('webgpu').getCurrentTexture(); seen(); d.queue.submit("
                       "[]); } } }); for (let i = 0; i < 5; i++) await run('x[i.x] = 1u;'); "
                       "delete Object.prototype.then; await red(); return (n > 0) + seen() })()"),
              S("true255,0,0,255"));
    CHECK_STR(ev(p, "errors"), S(""));
    page_free(p);
}

/**
 * Two pipelines with one layout need buffers of different sizes: the second is looked at as well.
 * @param b (Browser*)
 * @return (void)
 */
static void test_needs(Browser* b) {
    Page* p = open_lab(b, "localhost");
    CHECK_STR(
        wait_for(
            p, "(async () => { await start(); const l = d.createBindGroupLayout({entries: [{"
               "binding: 0, visibility: 4, buffer: {type: 'storage'}}]}), layout = "
               "d.createPipelineLayout({bindGroupLayouts: [l]}), make = v => "
               "d.createComputePipeline({layout, compute: {module: d.createShaderModule({code: "
               "'struct S { a: mat4x4f, b: array<u32> } @group(0) @binding(0) var<storage, "
               "read_write> x: ' + v + '; @compute @workgroup_size(1) fn main() {' + (v == 'S' ? "
               "'x.b[7] = 1u;' : 'x[0] = 1u;') + '}'})}}), small = make('array<u32>'), large = "
               "make('S'), buffer = d.createBuffer({size: 4, usage: 128}), g = d.createBindGroup("
               "{layout: l, entries: [{binding: 0, resource: {buffer}}]}); d.pushErrorScope("
               "'validation'); const e = d.createCommandEncoder(), c = e.beginComputePass(); "
               "c.setBindGroup(0, g); c.setPipeline(small); c.dispatchWorkgroups(1); "
               "c.setPipeline(large); c.dispatchWorkgroups(1); c.end(); e.finish(); return (await "
               "d.popErrorScope()).message })()"),
        S("a buffer of group 0 is smaller than the shader needs"));
    page_free(p);
}

/**
 * A texture that was destroyed gives its memory back, also while script keeps views of it.
 * @param b (Browser*)
 * @return (void)
 */
static void test_memory(Browser* b) {
    Page* p = open_lab(b, "localhost");
    CHECK_STR(wait_for(p, "(async () => { await start(); globalThis.views = []; for (let i = 0; i "
                          "< 24; i++) { const t = d.createTexture({size: [2048, 2048], format: "
                          "'rgba32float', usage: 20}); views.push(t.createView()); "
                          "d.queue.submit([]); await d.queue.onSubmittedWorkDone(); t.destroy(); }"
                          "d.queue.submit([]); await d.queue.onSubmittedWorkDone(); return "
                          "errors })().then(x => x + 'done')"),
              S("done"));

    CHECK(footprint() < 600ull << 20);
    page_free(p);
}

/**
 * A worker draws on a canvas of the page; and frames that go take their work along.
 * @param b (Browser*)
 * @return (void)
 */
static void test_elsewhere(Browser* b) {
    Page* p = open_lab(b, "localhost");
    ev(p, "const code = `onmessage = async e => { const d = await (await "
          "navigator.gpu.requestAdapter()).requestDevice(), x = e.data.getContext('webgpu'); "
          "x.configure({device: d, format: 'bgra8unorm'}); const c = d.createCommandEncoder(); "
          "c.beginRenderPass({colorAttachments: [{view: x.getCurrentTexture(), loadOp: 'clear', "
          "storeOp: 'store', clearValue: [0, 1, 0, 1]}]}).end(); d.queue.submit([c.finish()]); }`;"
          "const o = canvas.transferControlToOffscreen(); globalThis.worker = new Worker("
          "URL.createObjectURL(new Blob([code]))); worker.postMessage(o, [o])");
    Surface* s = surface_new(400, 300);
    u32 px     = 0;
    for (int i = 0; i < 400 && px != 0xFF00FF00u; i++) {
        page_step(p, 50);
        page_paint(p, s);
        px = s->px[10 * s->stride + 10];
        usleep(5000);
    }
    CHECK(px == 0xFF00FF00u);
    surface_free(s);
    CHECK_STR(wait_for(p,
                       "(async () => { for (let i = 0; i < 6; i++) { const f = "
                       "document.createElement('iframe'); f.src = '/'; document.body.append(f); "
                       "await new Promise(r => f.onload = r); const w = f.contentWindow, u = "
                       "w.eval('red().then(() => run(\"x[0] = 1u;\")); [canvas, start, () => "
                       "d]'); await new Promise(r => setTimeout(r, i * 20)); f.remove(); const "
                       "g = u[2](); u[0].getContext('webgpu'); if (g) { g.createBuffer({size: "
                       "64, usage: 8}); g.queue.submit([]); g.destroy(); } document.createElement"
                       "('canvas').getContext('2d').drawImage(u[0], 0, 0); } return 'done' })()"),
              S("done"));
    page_free(p);
    for (int i = 0; i < 500 && chips(false); i++)
        usleep(10000);
    CHECK(chips(false) == 0);
}

/**
 * Calls with random arguments: whatever happens, the browser stays and the chip is not given what
 * was not checked.
 * @param b (Browser*)
 * @return (void)
 */
static void test_random(Browser* b) {
    static const char fuzz[] =
        "let seed = 5; const rnd = n => (seed = (seed * 1103515245 + 12345) % 2147483648) % n;"
        "const num = () => [0, 1, 2, 3, 4, 7, 8, 16, 63, 64, 255, 256, 4096, 65536, 4294967295]["
        "rnd(15)]; const pick = a => a[rnd(a.length)]; const f = ['rgba8unorm', 'bgra8unorm', "
        "'r32uint', 'depth32float', 'depth24plus-stencil8', 'rgba16float', 'bc1-rgba-unorm', "
        "'rgb9e5ufloat', 'r8snorm']; async function chaos(rounds) { await start(); let bs = [], "
        "ts = [], vs = []; const t0 = performance.now(); for (let i = 0; i < rounds && "
        "performance.now() - t0 < 8000; i++) { try { bs.push(d.createBuffer({size: num() % 100000,"
        "usage: 1 + rnd(1023)})); ts.push(d.createTexture({size: [1 + rnd(70), 1 + rnd(70), 1 + "
        "rnd(7)], format: pick(f), usage: 1 + rnd(31), mipLevelCount: 1 + rnd(4), dimension: pick(["
        "'2d', '2d', '3d']), sampleCount: pick([1, 1, 4])})); vs.push(pick(ts).createView({"
        "baseMipLevel: rnd(3), baseArrayLayer: rnd(4), dimension: pick(['2d', '2d-array', 'cube', "
        "'3d'])})); const e = d.createCommandEncoder(); for (let k = rnd(4); k >= 0; k--) { "
        "const t = {texture: pick(ts), mipLevel: rnd(3), origin: [rnd(9), rnd(9), rnd(3)]}, u = "
        "{texture: pick(ts), origin: [rnd(9), rnd(9)]}, y = {buffer: pick(bs), offset: num(), "
        "bytesPerRow: 256 * rnd(4), rowsPerImage: rnd(80)}, z = [1 + rnd(64), 1 + rnd(64), "
        "rnd(3)]; [() => e.copyBufferToTexture(y, t, z), () => e.copyTextureToBuffer(t, y, z), "
        "() => e.copyTextureToTexture(t, u, z), () => e.copyBufferToBuffer(pick(bs), num(), "
        "pick(bs), num(), num()), () => e.clearBuffer(pick(bs), num(), num()), () => { const c = "
        "e.beginRenderPass({colorAttachments: [{view: pick(vs), resolveTarget: rnd(3) ? undefined "
        ": pick(vs), loadOp: 'clear', storeOp: 'store'}]}); c.setScissorRect(num(), num(), num(), "
        "num()); c.setIndexBuffer(pick(bs), 'uint32', num()); c.drawIndexedIndirect(pick(bs), "
        "num()); c.end() }][rnd(6)](); } const c = e.finish(); d.queue.writeBuffer(pick(bs), num(),"
        "new Uint8Array(num() % 5000)); d.queue.submit([c]); if (!rnd(9)) pick(bs).destroy(); if "
        "(!rnd(9)) pick(ts).destroy(); if (!rnd(6)) pick(bs).mapAsync(1 + rnd(2)).catch(() => 0);"
        "if (bs.length > 30) { bs = []; ts = [ts[0]]; vs = [vs[0]]; } } catch (x) { if (!(x "
        "instanceof TypeError || x instanceof RangeError || x instanceof DOMException)) throw x; }"
        "if (i % 50 == 49) await d.queue.onSubmittedWorkDone(); } await "
        "d.queue.onSubmittedWorkDone(); return errors.includes('lost') }";
    Page* p = open_lab(b, "localhost");
    ev(p, fuzz);
    CHECK_STR(wait_for(p, "chaos(3000)"), S("false"));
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
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    test_off(b);
    test_compute(b);
    test_picture(b);
    test_same_for_all(b);
    test_discreet(b);
    test_errors(b);
    test_loss(b);
    test_overtaken(b);
    test_needs(b);
    test_memory(b);
    test_elsewhere(b);
    test_random(b);
    browser_free(b);
    TEST_DONE();
}
