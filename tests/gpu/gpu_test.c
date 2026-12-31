#include "gpu_work.h"
#include "../../src/gpu/budget.h"
#include "../sandbox/children.h"
#include <stdio.h>

static int fails;

/**
 * Count and print a check that did not hold.
 * @param ok (bool)
 * @param what (const char*)
 * @return (void)
 */
static void check(bool ok, const char* what) {
    if (!ok) {
        printf("FAIL %s\n", what);
        fails++;
    }
}

enum { SIDE = 64, TARGET = 1, PROGRAM, VERTICES };

/**
 * Make the program that the tests draw with.
 * @param g (Gpu*)
 * @return (void)
 */
static void make_program(Gpu* g) {
    const GlslCaps caps = {0};
    const GlslLinkIn in = {0};
    Buf log             = {0};
    GlslShader* vs      = glsl_compile(S("attribute vec2 p; varying vec2 v;"
                                         "void main() { v = p; gl_Position = vec4(p, 0, 1); }"),
                                       false, &caps, &log);
    GlslShader* fs      = glsl_compile(S("precision mediump float; varying vec2 v; uniform vec4 c;"
                                         "void main() { gl_FragColor = c; }"),
                                       true, &caps, &log);
    GlslProgram* p      = glsl_ok(vs) && glsl_ok(fs) ? glsl_link(vs, fs, &in, &log) : NULL;
    check(p != NULL, "the program links");
    if (p) {
        const Buf* text = glsl_chip_text(p);
        gpu_put(g, GPU_PROGRAM_NEW, &(GpuProgram){.id = PROGRAM}, sizeof(GpuProgram), text->p,
                text->n);
    }
    glsl_free(vs);
    glsl_free(fs);
    glsl_program_free(p);
    buf_free(&log);
}

/**
 * Draw a triangle over the lower left half of a cleared target.
 * @param g (Gpu*)
 * @return (void)
 */
static void draw(Gpu* g) {
    static const f32 corners[] = {-1, -1, 1, -1, -1, 1};
    static const f32 uniform[] = {0, 1, 1, 0, 0, 0.5f, 1, 1};
    gpu_put(g, GPU_TEXTURE_NEW,
            &(GpuTexture){.id         = TARGET,
                          .format     = 70,
                          .samples    = 1,
                          .levels     = 1,
                          .w          = SIDE,
                          .h_         = SIDE,
                          .d          = 1,
                          .renderable = true,
                          .zero       = true},
            sizeof(GpuTexture), NULL, 0);
    gpu_put(g, GPU_BUFFER_NEW, &(GpuBuffer){.id = VERTICES, .size = sizeof corners},
            sizeof(GpuBuffer), corners, sizeof corners);
    gpu_put(g, GPU_TARGET, &(GpuTarget){.color[0].id = TARGET, .w = SIDE, .h_ = SIDE, .samples = 1},
            sizeof(GpuTarget), NULL, 0);
    GpuRaster r = {.viewport = {0, 0, SIDE, SIDE}, .far_z = 1, .scissor = {0, 0, SIDE, SIDE}};
    r.write[0]  = 15;
    gpu_put(g, GPU_RASTER, &r, sizeof r, NULL, 0);
    GpuClear c       = {.base[0] = GL_BASE_FLOAT, .write[0] = 15, .scissor = {0, 0, SIDE, SIDE}};
    const f32 red[4] = {1, 0, 0, 1};
    memcpy(c.color[0], red, sizeof red);
    gpu_put(g, GPU_CLEAR, &c, sizeof c, NULL, 0);
    GpuArrays a = {.buffer[0] = VERTICES};
    a.format[0] = GLSL_FETCH_F32 | 2 << 8 | GLSL_FETCH_ALIGNED;
    a.a[0]      = (GlslFetchAttrib){.stride = 8, .limit = 2};
    gpu_put(g, GPU_ARRAYS, &a, sizeof a, NULL, 0);
    for (u32 i = 0; i < 2; i++)
        gpu_put(g, GPU_UNIFORMS, &(GpuUniforms){.stage = i}, sizeof(GpuUniforms), uniform,
                sizeof uniform);
    gpu_put(g, GPU_DRAW, &(GpuDraw){.program = PROGRAM, .primitive = 3, .count = 3, .instances = 1},
            sizeof(GpuDraw), NULL, 0);
}

/**
 * Read the target back and look at two pixels of it.
 * @param g (Gpu*)
 * @return (void)
 */
static void look(Gpu* g) {
    gpu_put(g, GPU_TEXTURE_READ,
            &(GpuRegion){.id          = TARGET,
                         .w           = SIDE,
                         .h_          = SIDE,
                         .d           = 1,
                         .row_bytes   = SIDE * 4,
                         .image_bytes = SIDE * SIDE * 4},
            sizeof(GpuRegion), NULL, 0);
    const u8* px = gpu_wait(g, SIDE * SIDE * 4);
    check(px != NULL, "an answer");
    if (!px)
        return;
    const u8* low  = px + (5 * SIDE + 5) * 4;
    const u8* high = px + (60 * SIDE + 60) * 4;
    check(low[0] == 0 && low[1] == 128 && low[2] == 255 && low[3] == 255, "the triangle");
    check(high[0] == 255 && high[1] == 0 && high[2] == 0 && high[3] == 255, "the ground");
}

/**
 * A draw, and draws together, with more vertices than the limit end the work; the limit only sinks.
 * @return (void)
 */
static void limits(void) {
    static const struct {
        GpuLimit limit;
        int draws;
        bool lost;
    } cases[] = {{{.draw = 3, .submit = 6}, 2, false},
                 {{.draw = 2, .submit = 6}, 1, true},
                 {{.draw = 3, .submit = 6}, 3, true}};

    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        Gpu* g = gpu_open();
        check(g != NULL, "the process starts");
        if (!g)
            return;
        make_program(g);
        draw(g);
        look(g);
        GpuLimit low = cases[i].limit, high = {.draw = UINT32_MAX, .submit = UINT32_MAX};
        gpu_put(g, GPU_LIMIT, &low, sizeof low, NULL, 0);
        gpu_put(g, GPU_LIMIT, &high, sizeof high, NULL, 0);
        for (int n = 0; n < cases[i].draws; n++)
            gpu_put(g, GPU_DRAW,
                    &(GpuDraw){.program = PROGRAM, .primitive = 3, .count = 3, .instances = 1},
                    sizeof(GpuDraw), NULL, 0);
        check(!gpu_wait(g, 4) == cases[i].lost && gpu_lost(g) == cases[i].lost, "the limit");
        gpu_close(g);
    }
}

/**
 * A submission is cut after each pass; what was counted in one piece stays counted.
 * @return (void)
 */
static void pieces(void) {
    for (u32 passes = 2; passes <= 3; passes++) {
        Gpu* g = gpu_open();
        check(g != NULL, "the process starts");
        if (!g)
            return;
        make_program(g);
        draw(g);
        GpuLimit low = {.draw = 3, .submit = 6, .ms = SUBMIT_MS_MAX};
        gpu_put(g, GPU_LIMIT, &low, sizeof low, NULL, 0);
        gpu_wait(g, 4);
        Buf work = {0};
        for (u32 n = 0; n < passes; n++) {
            gpu_append(&work, GPU_DRAW,
                       &(GpuDraw){.program = PROGRAM, .primitive = 3, .count = 3, .instances = 1},
                       sizeof(GpuDraw), NULL, 0);
            gpu_append(&work, GPU_END, &(GpuWork){0}, sizeof(GpuWork), NULL, 0);
        }
        gpu_put(g, GPU_WORK, &(GpuWork){0}, sizeof(GpuWork), work.p, work.n);
        buf_free(&work);
        check(!gpu_wait(g, 4) == (passes == 3) && !gpu_slow(g), "pieces share one count");
        gpu_close(g);
    }
}

/**
 * Dispatches whose numbers the chip reads are counted on the chip; those too many do nothing.
 * @return (void)
 */
static void limits_indirect(void) {
    static const char text[] = "#include <metal_stdlib>\nusing namespace metal;\n"
                               "kernel void main0(device atomic_uint* o [[buffer(0)]])"
                               "{atomic_fetch_add_explicit(o,1u,memory_order_relaxed);}";

    enum { PIPE = 1, NUMBERS, OUT };

    static const struct {
        u32 groups, dispatches, ran;
    } cases[] = {{2, 1, 4}, {3, 1, 0}, {2, 3, 8}};

    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        Gpu* g = gpu_open();
        check(g != NULL, "the process starts");
        if (!g)
            return;
        const u32 numbers[] = {cases[i].groups, 1, 1};
        GpuLimit low        = {.draw = 4, .submit = 8};
        gpu_put(g, GPU_LIMIT, &low, sizeof low, NULL, 0);
        gpu_put(g, GPU_PIPELINE_NEW,
                &(GpuPipeline){.id = PIPE, .bytes = {sizeof text - 1}, .workgroup = {2, 1, 1}},
                sizeof(GpuPipeline), text, sizeof text - 1);
        gpu_put(g, GPU_BUFFER_NEW, &(GpuBuffer){.id = NUMBERS, .size = sizeof numbers},
                sizeof(GpuBuffer), numbers, sizeof numbers);
        gpu_put(g, GPU_BUFFER_NEW, &(GpuBuffer){.id = OUT, .size = 16}, sizeof(GpuBuffer), NULL, 0);
        Buf work        = {0};
        GpuWork compute = {0}, end = {0};
        GpuUse use     = {.id = PIPE};
        GpuBinds binds = {0};
        GpuBind out    = {.stage = GPU_STAGE_COMPUTE, .id = OUT, .size = 16, .written = true};
        gpu_append(&work, GPU_COMPUTE, &compute, sizeof compute, NULL, 0);
        gpu_append(&work, GPU_USE, &use, sizeof use, NULL, 0);
        gpu_append(&work, GPU_BIND, &binds, sizeof binds, &out, sizeof out);
        for (u32 n = 0; n < cases[i].dispatches; n++) {
            GpuDispatch d = {.indirect = NUMBERS};
            gpu_append(&work, GPU_DISPATCH, &d, sizeof d, NULL, 0);
            gpu_append(&work, GPU_USE, &use, sizeof use, NULL, 0);
        }
        gpu_append(&work, GPU_END, &end, sizeof end, NULL, 0);
        GpuWork all = {0};
        gpu_put(g, GPU_WORK, &all, sizeof all, work.p, work.n);
        gpu_put(g, GPU_BUFFER_READ, &(GpuBuffer){.from = OUT, .size = 4}, sizeof(GpuBuffer), NULL,
                0);
        const u8* got = gpu_wait(g, 4);
        u32 ran       = UINT32_MAX;
        if (got)
            memcpy(&ran, got, sizeof ran);
        check(ran == cases[i].ran, "dispatches within the limit");
        buf_free(&work);
        gpu_close(g);
    }
}

/**
 * Send what the browser never sends: a program that is none is only noted, a command that is none
 * ends the work, and nobody waits for it.
 * @param g (Gpu*)
 * @return (void)
 */
static void damage(Gpu* g) {
    static const char text[] = "no program at all {";
    gpu_put(g, GPU_PROGRAM_NEW, &(GpuProgram){.id = PROGRAM}, sizeof(GpuProgram), text,
            sizeof text - 1);
    gpu_put(g, GPU_DRAW, &(GpuDraw){.program = PROGRAM, .primitive = 3, .count = 3, .instances = 1},
            sizeof(GpuDraw), NULL, 0);
    look(g);
    const f64 begun = now_ms();
    gpu_put(g, GPU_OPS + 7, &(GpuFree){0}, sizeof(GpuFree), NULL, 0);
    check(!gpu_wait(g, 4) && gpu_lost(g), "a damaged command is the end");
    check(now_ms() - begun < 5000, "and it comes soon");
}

/**
 * Run the test.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    use_program(argv[0], "browser-child");
    const f64 begun = now_ms();
    Gpu* g          = gpu_open();
    check(g != NULL, "the process starts");
    if (!g)
        return 1;
    printf("started in %.1f ms\n", now_ms() - begun);
    make_program(g);
    draw(g);
    look(g);
    printf("first picture after %.1f ms, %.1f MB\n", now_ms() - begun, (f64)gpu_footprint(g) / 1e6);
    damage(g);
    gpu_close(g);
    limits();
#ifdef __APPLE__
    limits_indirect();
    pieces();
#endif
    printf("gpu: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
