#include "engine.h"
#include "image.h"
#include "sandbox.h"
#include "../sandbox/children.h"
#include "../test.h"
#include "../media/make.h"
#include "../media/standin.h"
#include "server.h"
#ifdef __APPLE__
#include <libproc.h>
#endif
#include <dirent.h>
#include <signal.h>
#include <unistd.h>

#define LAB                                                                                        \
    "<body style='margin:0'><canvas id=c width=64 height=64></canvas><script>"                     \
    "const canvas = document.getElementById('c'); let gl, events = '', got = '';"                  \
    "function begin(f, name = 'webgl') { gl = gl || canvas.getContext(name); if (!gl) return 0;"   \
    "const p = gl.createProgram(); const add = (t, s) => { const x = gl.createShader(t);"          \
    "gl.shaderSource(x, s); gl.compileShader(x); gl.attachShader(p, x); };"                        \
    "add(gl.VERTEX_SHADER, 'attribute vec2 p;varying vec2 v;void main(){v=p*.5+.5;"                \
    "gl_Position=vec4(p,0,1);}'); add(gl.FRAGMENT_SHADER, 'precision highp float;'"                \
    "+ 'varying vec2 v;' + f); gl.linkProgram(p); gl.useProgram(p);"                               \
    "gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer()); gl.bufferData(gl.ARRAY_BUFFER,"            \
    "new Float32Array([-1,-1,1,-1,-1,1,1,1]), gl.STATIC_DRAW); gl.enableVertexAttribArray(0);"     \
    "gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0); return p; }"                             \
    "const draw = () => gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);"                                   \
    "const read = (x, y, w = 1, h = 1) => { const a = new Uint8Array(w * h * 4);"                  \
    "gl.readPixels(x, y, w, h, gl.RGBA, gl.UNSIGNED_BYTE, a); return a.join() };"                  \
    "canvas.addEventListener('webglcontextlost', e => { events += 'lost '; e.preventDefault() });" \
    "canvas.addEventListener('webglcontextrestored', () => events += 'back ');"                    \
    "</script>"

#define RED "'void main(){gl_FragColor=vec4(1,0,0,1);}'"
#define SLOW                                                                                       \
    "'uniform float u;void main(){float a=v.x;for(int i=0;i<4000;i++)for(int k=0;k<4;k++)"         \
    "a=sin(a+u)*cos(a*1.7+v.y);gl_FragColor=vec4(a);}'"

static const Route routes[] = {
    {"/", "text/html", LAB, 0, 0,
     "Cross-Origin-Opener-Policy: same-origin\r\nCross-Origin-Embedder-Policy: require-corp\r\n",
     0},
    {"/v.mp4", "video/mp4", "@binary", 0, 0, NULL, 0},
    {0}};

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
 * Evaluate a script in a page and return the result as text; valid until the next call.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str ev(Page* p, const char* js) {
    static Buf b;
    b.n = 0;
    page_eval(p, str_c(js), &b);
    return buf_str(&b);
}

/**
 * Load the page of the tests from a host.
 * @param b (Browser*)
 * @param host (const char*)
 * @return (Page*)
 */
static Page* open_lab(Browser* b, const char* host) {
    Page* p = page_new(b, &(PageHost){.discreet = discreet}, 400, 300, 1);
    Buf u   = {0};
    buf_printf(&u, "http://%s:%d/", host, srv_port);
    page_navigate(p, buf_str(&u));
    page_run(p, 10000);
    buf_free(&u);
    return p;
}

/**
 * Give a page time until a script says "true"; false when it never does.
 * @param p (Page*)
 * @param js (const char*)
 * @param ms (f64)
 * @return (bool)
 */
static bool until(Page* p, const char* js, f64 ms) {
    for (const f64 end = now_ms() + ms; now_ms() < end;) {
        page_step(p, 50);
        if (str_eq(ev(p, js), S("true")))
            return true;
        usleep(2000);
    }
    return false;
}

/**
 * Kill the processes for the chip that this one has started.
 * @return (int) how many there were
 */
static int kill_chips(void) {
    int found = 0;
#ifdef __APPLE__
    pid_t all[64];
    const int n = proc_listchildpids(getpid(), all, sizeof all);
    for (int i = 0; i < n; i++) {
        char path[PROC_PIDPATHINFO_MAXSIZE] = "";
        proc_pidpath(all[i], path, sizeof path);
        if (strstr(path, "browser-child-gpu")) {
            kill(all[i], SIGKILL);
            found++;
        }
    }
#else
    DIR* d = opendir("/proc");
    for (const struct dirent* e = d ? readdir(d) : NULL; e; e = readdir(d)) {
        char path[320], name[64] = "";
        int parent = 0;
        snprintf(path, sizeof path, "/proc/%s/stat", e->d_name);
        FILE* f = fopen(path, "r");
        if (!f)
            continue;
        if (fscanf(f, "%*d (%63[^)]) %*c %d", name, &parent) == 2 && parent == (int)getpid() &&
            !strncmp(name, "browser-child-g", 15)) {
            kill((pid_t)atoi(e->d_name), SIGKILL);
            found++;
        }
        fclose(f);
    }
    if (d)
        closedir(d);
#endif
    return found;
}

/**
 * What is drawn can be read, and is on the page after the next frame.
 * @param b (Browser*)
 * @return (void)
 */
static void test_picture(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, "!!begin(" RED ") && (draw(), read(5, 5))"), S("255,0,0,255"));
    CHECK_STR(ev(p, "gl.getError() + ',' + (typeof WebGL2RenderingContext)"), S("0,function"));
    ev(p, "requestAnimationFrame(function f() { draw(); requestAnimationFrame(f) })");
    Surface* s = surface_new(400, 300);
    u32 pixel  = 0;
    for (int i = 0; i < 200 && pixel != 0xFFFF0000u; i++) {
        page_step(p, 50);
        page_paint(p, s);
        pixel = s->px[10 * s->stride + 10];
        usleep(5000);
    }
    CHECK(pixel == 0xFFFF0000u);
    surface_free(s);
    CHECK_STR(ev(p, "gl.getError(); [new SharedArrayBuffer(12), new Uint8Array(new "
                    "SharedArrayBuffer(6)), new ArrayBuffer(3)].map(x => { gl.bufferData("
                    "gl.ARRAY_BUFFER, x, gl.STATIC_DRAW); return gl.getBufferParameter("
                    "gl.ARRAY_BUFFER, gl.BUFFER_SIZE) }).join() + ' ' + gl.getError()"),
              S("12,6,3 0"));
    ev(p, "begin(" RED ")");
    CHECK_STR(ev(p, "draw(); const d = document.createElement('canvas').getContext('2d');"
                    "d.drawImage(canvas, 0, 0); d.getImageData(3, 3, 1, 1).data.join()"),
              S("255,0,0,255"));
    page_free(p);
}

/**
 * A picture of a page that was drawn once has it, without any frame in between.
 * @param b (Browser*)
 * @return (void)
 */
static void test_still(Browser* b) {
    Page* p    = open_lab(b, "open.localhost");
    Surface* s = surface_new(400, 300);
    CHECK_STR(ev(p, "!!begin(" RED ") && (draw(), true)"), S("true"));
    page_paint(p, s);
    CHECK(s->px[10 * s->stride + 10] == 0xFFFF0000u);
    ev(p, "gl.clearColor(0, 1, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT)");
    page_paint_part(p, (Rect){0, 0, 400, 300}, 1, s);
    CHECK(s->px[10 * s->stride + 10] == 0xFF00FF00u);
    surface_free(s);
    page_free(p);
}

/**
 * Names and limits are the same everywhere, and large pictures are not exact for discreet sites.
 * @param b (Browser*)
 * @return (void)
 */
static void test_discreet(Browser* b) {
    static const char ask[] =
        "(() => { const g = document.createElement('canvas').getContext('webgl2'), x = "
        "g.getExtension('WEBGL_debug_renderer_info'); return [g.VENDOR, g.RENDERER, "
        "x.UNMASKED_VENDOR_WEBGL, x.UNMASKED_RENDERER_WEBGL, g.MAX_TEXTURE_SIZE, g.MAX_SAMPLES, "
        "g.MAX_VARYING_VECTORS, g.MAX_UNIFORM_BLOCK_SIZE].map(n => g.getParameter(n)).join('|') "
        "})()";
    static const char sum[] =
        "!!begin('void main(){gl_FragColor=vec4(fract(sin(v.x*91.)*43.),v.y,v.x*v.y,1);}') && "
        "(draw(), read(0, 0, 64, 64).split(',').reduce((a, v, i) => (a * 31 + +v) % 1e9, 7))";
    Page *open = open_lab(b, "open.localhost"), *one = open_lab(b, "hidden1.localhost"),
         *two = open_lab(b, "hidden2.localhost");
    Buf said  = {0};
    buf_puts(&said, ev(open, ask));
    printf(STR_FMT "\n", STR_ARG(buf_str(&said)));
    CHECK(str_find(buf_str(&said), S("Apple M")) < 0 && said.n > 20);
    CHECK_STR(ev(one, ask), buf_str(&said));
    said.n = 0;
    buf_puts(&said, ev(one, sum));
    CHECK(said.n > 2);
    CHECK_STR(ev(one, sum), buf_str(&said));
    CHECK(!str_eq(ev(two, sum), buf_str(&said)));
    CHECK(!str_eq(ev(open, sum), buf_str(&said)));
    buf_free(&said);
    page_free(open);
    page_free(one);
    page_free(two);
}

#define SQUARES                                                                                    \
    "function squares(name) { canvas.width = canvas.height = 64; gl = canvas.getContext(name);"    \
    "const m = gl.getExtension('WEBGL_multi_draw'); if (!m) return 'none';"                        \
    "const p = gl.createProgram(), add = (t, s) => { const x = gl.createShader(t);"                \
    "gl.shaderSource(x, s); gl.compileShader(x); gl.attachShader(p, x); };"                        \
    "add(gl.VERTEX_SHADER, '#extension GL_ANGLE_multi_draw:require\\nattribute vec2 p;varying "    \
    "float n;void main(){n=float(gl_DrawID+1)/255.;gl_Position=vec4(p,0,1);}');"                   \
    "add(gl.FRAGMENT_SHADER, 'precision highp float;varying float n;void main(){"                  \
    "gl_FragColor=vec4(n,0,0,1);}'); gl.linkProgram(p); gl.useProgram(p); const v = [], x = [];"   \
    "for (let i = 0; i < 4; i++) { const a = i / 2 - 1, b = a + .5; v.push(a, -1, b, -1, a, 1, "   \
    "a, 1, b, -1, b, 1); for (let k = 0; k < 6; k++) x.push(i * 6 + k); }"                         \
    "gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer()); gl.bufferData(gl.ARRAY_BUFFER, new "       \
    "Float32Array(v), gl.STATIC_DRAW); gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, "  \
    "2, gl.FLOAT, false, 0, 0); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, gl.createBuffer());"        \
    "gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint16Array(x), gl.STATIC_DRAW); globalThis.m = "  \
    "m; return look(); }"                                                                          \
    "const look = () => { const r = [2, 18, 34, 50].map(x => read(x, 9).split(',')[0]);"           \
    "gl.clear(gl.COLOR_BUFFER_BIT); return r + ' ' + gl.getError(); };"

/**
 * One call draws several things, and nothing at all when a part of it is wrong.
 * @param b (Browser*)
 * @return (void)
 */
static void test_multi(Browser* b) {
    static const char* const names[] = {"squares('webgl')", "squares('webgl2')"};
    for (int i = 0; i < 2; i++) {
        Page* p = open_lab(b, "open.localhost");
        ev(p, SQUARES);
        CHECK_STR(ev(p, names[i]), S("0,0,0,0 0"));
        CHECK_STR(ev(p, "m.multiDrawArraysWEBGL(gl.TRIANGLES, [9, 0, 6, 18], 1, [6, 6, 6], 0, 3); "
                        "look()"),
                  S("1,2,0,3 0"));
        CHECK_STR(ev(p, "m.multiDrawElementsWEBGL(gl.TRIANGLES, new Int32Array([6, 0, 6]), 0, "
                        "gl.UNSIGNED_SHORT, new Int32Array([24, 0, 36]), 0, 3); look()"),
                  S("0,0,1,3 0"));
        CHECK_STR(ev(p, "m.multiDrawArraysInstancedWEBGL(gl.TRIANGLES, [0, 6], 0, [6, 6], 0, "
                        "[0, 2], 0, 2); look()"),
                  S("0,2,0,0 0"));
        CHECK_STR(ev(p, "m.multiDrawArraysWEBGL(gl.TRIANGLES, [0, 6], 0, [6, -6], 0, 2); look()"),
                  S("0,0,0,0 1281"));
        CHECK_STR(ev(p, "m.multiDrawArraysWEBGL(gl.TRIANGLES, [0, 6], 1, [6, 6], 0, 2); look()"),
                  S("0,0,0,0 1282"));
        CHECK_STR(ev(p, "m.multiDrawArraysWEBGL(gl.TRIANGLES, [0], 2 ** 40, [6], 0, 1); look()"),
                  S("0,0,0,0 1282"));
        page_free(p);
    }
}

/**
 * Layers of a texture with depth: turned over when they come from a canvas, refused when they come
 * from an array, and empty ones are always fine.
 * @param b (Browser*)
 * @return (void)
 */
static void test_layers(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, "gl = canvas.getContext('webgl2'); const T = gl.TEXTURE_2D_ARRAY;"
                    "gl.bindTexture(T, gl.createTexture()); gl.pixelStorei("
                    "gl.UNPACK_FLIP_Y_WEBGL, true); const put = x => { gl.texSubImage3D(T, 0, 0, "
                    "0, 1, 2, 2, 1, gl.RGBA, gl.UNSIGNED_BYTE, x); return gl.getError() };"
                    "gl.texImage3D(T, 0, gl.RGBA8, 2, 2, 2, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);"
                    "gl.getError()"),
              S("0"));
    CHECK_STR(ev(p, "put(new Uint8Array(16))"), S("1282"));
    CHECK_STR(ev(p, "const e = document.createElement('canvas'); e.width = e.height = 2;"
                    "const q = e.getContext('2d'); q.fillStyle = '#f00'; q.fillRect(0, 0, 2, 1);"
                    "q.fillStyle = '#00f'; q.fillRect(0, 1, 2, 1); put(e)"),
              S("0"));
    CHECK_STR(ev(p, "gl.bindFramebuffer(gl.FRAMEBUFFER, gl.createFramebuffer());"
                    "gl.framebufferTextureLayer(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, "
                    "gl.getParameter(gl.TEXTURE_BINDING_2D_ARRAY), 0, 1);"
                    "read(0, 0) + ' ' + read(0, 1)"),
              S("0,0,255,255 255,0,0,255"));
    page_free(p);
}

/**
 * Edges are smoothed exactly where the context says that they are.
 * @param b (Browser*)
 * @return (void)
 */
static void test_smooth(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, "begin(" RED "); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array("
                    "[-1,-1,1,-.9,-1,.7]), gl.STATIC_DRAW); gl.drawArrays(gl.TRIANGLES, 0, 3);"
                    "const a = new Uint8Array(64 * 64 * 4); gl.readPixels(0, 0, 64, 64, gl.RGBA,"
                    "gl.UNSIGNED_BYTE, a); const part = a.some((v, i) => i % 4 == 0 && v > 0 && "
                    "v < 255); String(part == gl.getContextAttributes().antialias)"),
              S("true"));
    CHECK_STR(ev(p,
                 "gl = document.createElement('canvas').getContext('webgl2'); const smooth = "
                 "gl.getContextAttributes().antialias, r = gl.createRenderbuffer();"
                 "gl.bindRenderbuffer(gl.RENDERBUFFER, r); gl.renderbufferStorageMultisample("
                 "gl.RENDERBUFFER, 4, gl.RGBA8, 4, 4); const told = [gl.getRenderbufferParameter("
                 "gl.RENDERBUFFER, gl.RENDERBUFFER_SAMPLES), gl.getParameter(gl.MAX_SAMPLES),"
                 "gl.getInternalformatParameter(gl.RENDERBUFFER, gl.RGBA8, gl.SAMPLES)[0] || 0];"
                 "gl.bindFramebuffer(gl.FRAMEBUFFER, gl.createFramebuffer());"
                 "gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0,"
                 "gl.RENDERBUFFER, r); told.push(gl.getParameter(gl.SAMPLES));"
                 "told.join() == (smooth ? '4,4,4,4' : '0,0,0,0') && gl.getError() + ''"),
              S("0"));
    page_free(p);
}

/**
 * A frame of a video fills a texture of the video's size, though it was decoded smaller.
 * @param b (Browser*)
 * @return (void)
 */
static void test_video(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, "gl = canvas.getContext('webgl2'); const v = document.createElement('video'); "
          "v.muted = true; v.src = '/v.mp4'");
    CHECK(until(p, "v.readyState == 4", 10000));
    CHECK_STR(ev(p, "const t = gl.createTexture(); gl.bindTexture(gl.TEXTURE_2D, t);"
                    "gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, v);"
                    "gl.bindFramebuffer(gl.FRAMEBUFFER, gl.createFramebuffer());"
                    "gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, "
                    "gl.TEXTURE_2D, t, 0); const corner = read(319, 239).split(',');"
                    "[v.videoWidth, v.videoHeight, gl.getError(), corner[3]].join()"),
              S("320,240,0,255"));
    page_free(p);
}

/**
 * A page whose process dies is told, gets a new one, and after a few times none any more.
 * @param b (Browser*)
 * @return (void)
 */
static void test_loss(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, "!!begin(" RED ") && (draw(), read(5, 5))"), S("255,0,0,255"));
    for (int i = 0; i < 2; i++) {
        CHECK(kill_chips() == 1);
        CHECK_STR(ev(p, "events = ''; draw(); read(0, 0)"), S("0,0,0,0"));
        CHECK(until(p, "events == 'lost back '", 5000));
        CHECK_STR(ev(p, "!gl.isContextLost() && !!begin(" RED ") && (draw(), read(5, 5))"),
                  S("255,0,0,255"));
    }
    kill_chips();
    ev(p, "events = ''; draw(); read(0, 0)");
    CHECK(!until(p, "events != 'lost '", 700));
    CHECK_STR(ev(p, "String(document.createElement('canvas').getContext('webgl'))"), S("null"));
    page_free(p);
    p = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, "begin(" RED "); const x = gl.getExtension('WEBGL_lose_context'); "
                    "x.loseContext(); gl.isContextLost() + ',' + gl.getError()"),
              S("true,37442"));
    CHECK(until(p, "events == 'lost '", 3000));
    ev(p, "x.restoreContext()");
    CHECK(until(p, "events == 'lost back '", 3000));
    page_free(p);
}

#define CAPTURE                                                                                    \
    "gl = canvas.getContext('webgl2'); const p = gl.createProgram(), add = (t, s) => { const x = " \
    "gl.createShader(t); gl.shaderSource(x, '#version 300 es\\n' + s); gl.compileShader(x); "      \
    "gl.attachShader(p, x) }; add(gl.VERTEX_SHADER, 'out vec4 v;void main(){v=vec4(gl_VertexID);"  \
    "gl_Position=v;}'); add(gl.FRAGMENT_SHADER, 'precision highp float;out vec4 c;void main(){"    \
    "c=vec4(1);}'); gl.transformFeedbackVaryings(p, ['v'], gl.SEPARATE_ATTRIBS);"                  \
    "gl.linkProgram(p); gl.useProgram(p); const T = gl.TRANSFORM_FEEDBACK_BUFFER, b = "            \
    "gl.createBuffer(); gl.bindBufferBase(T, 0, b); gl.bufferData(T, 64, gl.STATIC_DRAW);"

/**
 * Transform feedback never writes beyond its buffers, whatever script says there is to draw.
 * @param b (Browser*)
 * @return (void)
 */
static void test_capture(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, CAPTURE "gl.beginTransformFeedback(gl.POINTS); gl.drawArrays(gl.POINTS, 0, 4);"
                            "gl.getError()"),
              S("0"));
    CHECK_STR(ev(p, "gl.drawArrays(gl.POINTS, 0, 1); gl.getError()"), S("1282"));
    CHECK_STR(ev(p, "gl.endTransformFeedback(); gl.beginTransformFeedback(gl.POINTS);"
                    "gl.drawArraysInstanced(gl.POINTS, 0, 2 ** 31 - 1, 2 ** 31 - 1);"
                    "gl.drawArraysInstanced(gl.POINTS, 0, 2 ** 30, 2 ** 30); gl.getError()"),
              S("1282"));
    CHECK_STR(ev(p, "gl.deleteBuffer(b); gl.drawArrays(gl.POINTS, 0, 0); gl.getError() + ',' + "
                    "(gl.drawArrays(gl.POINTS, 0, 1), gl.getError()) + ',' + gl.isContextLost()"),
              S("1282,1282,false"));
    page_free(p);
}

/**
 * Rows and images that are so far apart that the bytes between them are more than 64 bits can count
 * are refused: neither other memory is read into a texture, nor pixels written there.
 * @param b (Browser*)
 * @return (void)
 */
static void test_far_rows(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, "gl = canvas.getContext('webgl2'); const T = gl.TEXTURE_2D_ARRAY, F = gl.RGBA32F;"
          "gl.bindTexture(T, gl.createTexture()); gl.texStorage3D(T, 1, F, 1, 1, 8);"
          "gl.getExtension('EXT_color_buffer_float'); const set = (...v) => { ['UNPACK_ROW_LENGTH',"
          "'UNPACK_IMAGE_HEIGHT', 'UNPACK_SKIP_ROWS', 'UNPACK_SKIP_IMAGES', 'PACK_ROW_LENGTH',"
          "'PACK_SKIP_ROWS'].forEach((k, i) => gl.pixelStorei(gl[k], v[i] || 0)) };"
          "const put = d => { gl.texSubImage3D(T, 0, 0, 0, 0, 1, 1, d, gl.RGBA, gl.FLOAT, "
          "new Float32Array(64)); return gl.getError() };");
    CHECK_STR(ev(p, "put(8)"), S("0"));
    CHECK_STR(ev(p, "set(2 ** 30, 2 ** 29); put(3)"), S("1282"));
    CHECK_STR(ev(p, "set(2 ** 30 + 4, 2 ** 30 - 4); put(2)"), S("1282"));
    CHECK_STR(ev(p, "set(2 ** 30, 0, 2 ** 30); put(1)"), S("1282"));
    CHECK_STR(ev(p, "gl.bindFramebuffer(gl.FRAMEBUFFER, gl.createFramebuffer());"
                    "gl.framebufferTextureLayer(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, "
                    "gl.getParameter(gl.TEXTURE_BINDING_2D_ARRAY), 0, 0);"
                    "const get = (y, h) => { gl.readPixels(0, y, 1, h, gl.RGBA, gl.FLOAT, new "
                    "Float32Array(64)); return gl.getError() }; set(); get(0, 1)"),
              S("0"));
    CHECK_STR(ev(p, "set(0, 0, 0, 0, 2 ** 30, 2 ** 30); get(0, 1)"), S("1282"));
    CHECK_STR(ev(p, "set(0, 0, 0, 0, 2 ** 30); get(-(2 ** 30), 2 ** 30 + 1)"), S("1282"));
    CHECK_STR(ev(p, "set(); get(-(2 ** 31), 2)"), S("0"));
    page_free(p);
}

/**
 * A page that makes one context after the other keeps the newest, and other pages get theirs.
 * @param b (Browser*)
 * @return (void)
 */
static void test_many(Browser* b) {
    Page *p = open_lab(b, "open.localhost"), *q = open_lab(b, "hidden1.localhost");
    CHECK_STR(ev(p, "const all = []; for (let i = 0; i < 40; i++) all.push(document.createElement("
                    "'canvas').getContext(i % 2 ? 'webgl' : 'webgl2')); all.filter(x => x && "
                    "!x.isContextLost()).length + ',' + all.indexOf(null) + ',' + "
                    "all[39].isContextLost()"),
              S("16,-1,false"));
    CHECK_STR(ev(q, "!!begin(" RED ") && (draw(), read(5, 5))"), S("255,0,0,255"));
    CHECK_STR(ev(p, "gl = all[39]; begin(" RED "); draw(); read(5, 5)"), S("255,0,0,255"));
    page_free(p);
    page_free(q);
}

/**
 * Script that runs while a context is being made can make another one: the canvas has that one
 * then, and no second one.
 * @param b (Browser*)
 * @return (void)
 */
static void test_reentry(Browser* b) {
    static const char trick[] =
        "(c => { let inner; const outer = c.getContext('webgl', { get alpha() { inner = inner || "
        "c.getContext('webgl2'); return true } }); return outer === null && inner && inner === "
        "c.getContext('webgl2') })";
    Page* p = open_lab(b, "open.localhost");
    char js[600];
    snprintf(js, sizeof js, "const t = %s; [canvas, new OffscreenCanvas(9, 9)].map(t).join()",
             trick);
    CHECK_STR(ev(p, js), S("true,true"));
    CHECK_STR(ev(p, "(o => { try { o.getContext('webgl', { get alpha() { structuredClone(o, { "
                    "transfer: [o] }) } }) } catch (e) { return e.name } })(new "
                    "OffscreenCanvas(4, 4))"),
              S("InvalidStateError"));
    page_free(p);
}

/**
 * A level that does not belong to the first one has no place at the chip: it can be written to, but
 * is never drawn into or read as something it is not.
 * @param b (Browser*)
 * @return (void)
 */
static void test_stray(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, "gl = canvas.getContext('webgl2'); const T = gl.TEXTURE_2D, t = "
                    "gl.createTexture(), I = gl.texImage2D.bind(gl); gl.bindTexture(T, t);"
                    "I(T, 0, gl.RGBA32F, 8, 8, 0, gl.RGBA, gl.FLOAT, null);"
                    "I(T, 1, gl.R8, 64, 64, 0, gl.RED, gl.UNSIGNED_BYTE, new Uint8Array(4096));"
                    "gl.texSubImage2D(T, 1, 0, 0, 64, 64, gl.RED, gl.UNSIGNED_BYTE, new "
                    "Uint8Array(4096)); gl.texParameteri(T, gl.TEXTURE_BASE_LEVEL, 1);"
                    "const e = gl.getError(); gl.bindFramebuffer(gl.FRAMEBUFFER, "
                    "gl.createFramebuffer()); gl.framebufferTexture2D(gl.FRAMEBUFFER, "
                    "gl.COLOR_ATTACHMENT0, T, t, 1); e + ',' + (gl.checkFramebufferStatus("
                    "gl.FRAMEBUFFER) == gl.FRAMEBUFFER_COMPLETE)"),
              S("0,false"));
    page_free(p);
}

#define RANDOM                                                                                     \
    "function wild(name, seed, turns) { const canvas = document.createElement('canvas');"          \
    "canvas.width = canvas.height = 32; const gl = canvas.getContext(name); if (!gl) return "      \
    "'none';"                                                                                      \
    "const r = n => { seed = (seed * 48271) % 2147483647; return seed % n; };"                     \
    "const pick = a => a[r(a.length)];"                                                            \
    "const calls = [], names = []; for (const k in gl) (typeof gl[k] == 'function' ? calls : "     \
    "typeof gl[k] == 'number' ? names : []).push(k);"                                              \
    "const skip = ['finish', 'flush', 'getExtension', 'isContextLost'];"                           \
    "const numbers = [-1, 0, 0, 1, 1, 2, 3, 4, 5, 8, 16, 31, 33, 255, 256, 1000, 65536, "          \
    "2147483647,"                                                                                  \
    "-2147483648, 0.5, NaN]; const objects = [null, gl2 = canvas];"                                \
    "for (const x of gl.getSupportedExtensions()) if (x != 'WEBGL_lose_context') "                 \
    "gl.getExtension(x);"                                                                          \
    "const text = ['void main(){}', 'attribute vec4 a;uniform mat4 m;varying vec4 v;void main(){'" \
    "+ 'v=a;gl_Position=m*a;}', 'precision mediump float;uniform sampler2D s[2];varying vec4 v;'"  \
    "+ 'void main(){gl_FragColor=texture2D(s[1],v.xy)+v;}', 'a', 'm', 's', 's[1]', 'v', ''];"      \
    "const value = () => { switch (r(12)) { case 0: case 1: case 2: return pick(objects);"         \
    "case 3: case 4: return pick(numbers); case 5: return pick(text); case 6: return new "         \
    "(pick([Uint8Array, Float32Array, Uint16Array, Int32Array]))(r(300)); case 7: return canvas;"  \
    "case 8: return [r(9), r(9), r(9), r(9)]; case 9: return !r(2);"                               \
    "default: return gl[pick(names)]; } };"                                                        \
    "let good = 0; for (let i = 0; i < turns; i++) { const k = r(4) ? pick(calls) : "              \
    "pick(calls.filter(c => c.startsWith('create') || c.startsWith('bind'))); "                    \
    "if (skip.includes(k)) continue; const a = []; for (let n = r(10); n >= 0; n--) a.push("       \
    "value()); if (k == 'createShader') a[0] = r(2) ? gl.VERTEX_SHADER : gl.FRAGMENT_SHADER; "     \
    "try { const o = gl[k](...a); if (o && typeof o == 'object' && objects.length < 400) "         \
    "objects.push(o); good++; } catch (e) {} } return good > turns / 20; } let gl2;"

/**
 * No order of calls and no arguments do harm; the context may be lost on the way.
 * @param b (Browser*)
 * @return (void)
 */
static void test_random(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, RANDOM);
    for (int i = 1; i <= 12; i++) {
        char js[80];
        snprintf(js, sizeof js, "String(wild('%s', %d, 4000))", i % 2 ? "webgl" : "webgl2",
                 i * 7919);
        const Str r = ev(p, js);
        CHECK(str_eq(r, S("true")) || str_eq(r, S("none")));
        page_step(p, 20);
    }
    page_free(p);
}

/**
 * A shader that takes long holds up its own page and not the browser.
 * @param b (Browser*)
 * @return (void)
 */
static void test_slow(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, "canvas.width = canvas.height = 1024; begin(" SLOW "); let n = 0;"
          "requestAnimationFrame(function f() { draw(); n++; requestAnimationFrame(f) })");
    f64 longest     = 0;
    const f64 begun = now_ms();
    while (now_ms() - begun < 3000) {
        const f64 at = now_ms();
        page_step(p, 20);
        longest = MAX(longest, now_ms() - at);
        usleep(1000);
    }
    const Str drawn = ev(p, "n");
    printf("the longest step took %.0f ms; " STR_FMT " frames in 3 s\n", longest, STR_ARG(drawn));
    CHECK(longest < 1000);
    CHECK_STR(ev(p, "n > 1 && !gl.isContextLost()"), S("true"));
    page_free(p);
}

/**
 * When script draws faster than the chip works, the last frame is the one that stays, and what
 * was not to be kept does not come through in it.
 * @param b (Browser*)
 * @return (void)
 */
static void test_last_frame(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, "canvas.width = canvas.height = 512; begin(" SLOW "); let n = 0;"
          "requestAnimationFrame(function f() { n++; gl.enable(gl.SCISSOR_TEST);"
          "gl.scissor(n % 2 * 256, 0, 256, 512); draw(); gl.clearColor(0, n / 255, 0, 1);"
          "gl.clear(gl.COLOR_BUFFER_BIT); gl.disable(gl.SCISSOR_TEST);"
          "if (n < 40) requestAnimationFrame(f) })");
    CHECK(until(p, "n == 40", 20000));
    Surface* s = surface_new(400, 300);
    u32 left = 0, right = 0;
    for (int i = 0; i < 200 && left != 0xFF002800u; i++) {
        page_step(p, 50);
        page_paint(p, s);
        left  = s->px[10 * s->stride + 10];
        right = s->px[10 * s->stride + 300];
        usleep(5000);
    }
    CHECK(left == 0xFF002800u);
    CHECK(right == 0xFFFFFFFFu);
    surface_free(s);
    page_free(p);
}

#define KIT                                                                                        \
    "function prog(vs, fs, varyings) { const p = gl.createProgram(); const add = (t, s) => {"      \
    "const x = gl.createShader(t); gl.shaderSource(x, s); gl.compileShader(x);"                    \
    "if (!gl.getShaderParameter(x, gl.COMPILE_STATUS)) got += gl.getShaderInfoLog(x);"             \
    "gl.attachShader(p, x); }; add(gl.VERTEX_SHADER, vs); add(gl.FRAGMENT_SHADER, fs);"            \
    "if (varyings) gl.transformFeedbackVaryings(p, varyings, gl.INTERLEAVED_ATTRIBS);"             \
    "gl.linkProgram(p); if (!gl.getProgramParameter(p, gl.LINK_STATUS))"                           \
    "got += gl.getProgramInfoLog(p); gl.useProgram(p); return p }"                                 \
    "const one = 'attribute vec2 p;varying vec2 v;void "                                           \
    "main(){v=p*.5+.5;gl_Position=vec4(p,0,1);}'"                                                  \
    ", three = '#version 300 es\\nin vec2 p;out vec2 v;void main(){v=p*.5+.5;"                     \
    "gl_Position=vec4(p,0,1);}', head = 'precision highp float;varying vec2 v;', head3 ="          \
    "'#version 300 es\\nprecision highp float;precision highp int;in vec2 v;';"                    \
    "function start(name) { gl = canvas.getContext(name); if (!gl) return false;"                  \
    "gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer()); gl.bufferData(gl.ARRAY_BUFFER,"            \
    "new Float32Array([-1,-1,1,-1,-1,1,1,1]), gl.STATIC_DRAW); gl.enableVertexAttribArray(0);"     \
    "gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0); return true }"                           \
    "function texture(target = gl.TEXTURE_2D, filter = gl.NEAREST) { const t = "                   \
    "gl.createTexture();"                                                                          \
    "gl.bindTexture(target, t); gl.texParameteri(target, gl.TEXTURE_MIN_FILTER, filter);"          \
    "gl.texParameteri(target, gl.TEXTURE_MAG_FILTER, gl.NEAREST);"                                 \
    "gl.texParameteri(target, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);"                               \
    "gl.texParameteri(target, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE); return t }"                    \
    "const quad = () => (draw(), read(5, 5));"                                                     \
    "function into(internal, format, type) { const t = texture(); gl.texImage2D(gl.TEXTURE_2D, 0," \
    "internal, 4, 4, 0, format, type, null); const f = gl.createFramebuffer();"                    \
    "gl.bindFramebuffer(gl.FRAMEBUFFER, f); gl.framebufferTexture2D(gl.FRAMEBUFFER,"               \
    "gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, t, 0); gl.viewport(0, 0, 4, 4); return t }"

#define SHOW "prog(one, head + 'uniform sampler2D s;void main(){gl_FragColor=texture2D(s,v);}');"

/**
 * Textures of the formats of WebGL 1, uploaded from arrays and sampled.
 * @param b (Browser*)
 * @return (void)
 */
static void test_formats(Browser* b) {
    static const char* const cases[][2] = {
        {"gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([10,20,30,255])", "10,20,30,255"},
        {"gl.RGB, gl.UNSIGNED_BYTE, new Uint8Array([10,20,30])", "10,20,30,255"},
        {"gl.LUMINANCE, gl.UNSIGNED_BYTE, new Uint8Array([40])", "40,40,40,255"},
        {"gl.LUMINANCE_ALPHA, gl.UNSIGNED_BYTE, new Uint8Array([40,255])", "40,40,40,255"},
        {"gl.ALPHA, gl.UNSIGNED_BYTE, new Uint8Array([255])", "0,0,0,255"},
        {"gl.RGB, gl.UNSIGNED_SHORT_5_6_5, new Uint16Array([0xF800])", "255,0,0,255"},
        {"gl.RGBA, gl.UNSIGNED_SHORT_4_4_4_4, new Uint16Array([0x0F0F])", "0,255,0,255"},
        {"gl.RGBA, gl.UNSIGNED_SHORT_5_5_5_1, new Uint16Array([0x003F])", "0,0,255,255"},
        {"gl.RGBA, gl.FLOAT, new Float32Array([1,0,1,1])", "255,0,255,255"},
        {"gl.RGBA, gl.getExtension('OES_texture_half_float').HALF_FLOAT_OES, "
         "new Uint16Array([0,0x3C00,0x3C00,0x3C00])",
         "0,255,255,255"}};
    Page* p = open_lab(b, "open.localhost");
    ev(p, KIT);
    CHECK_STR(ev(p, "start('webgl') && !!gl.getExtension('OES_texture_float')"), S("true"));
    CHECK_STR(ev(p, SHOW "texture(); got"), S(""));
    for (size_t i = 0; i < ARRAY_LEN(cases); i++) {
        Buf js = {0};
        buf_printf(&js,
                   "((f, t, d) => { gl.texImage2D(gl.TEXTURE_2D, 0, f, 1, 1, 0, f, t, d);"
                   "return quad() + ' ' + gl.getError() })(%s)",
                   cases[i][0]);
        Buf want = {0};
        buf_printf(&want, "%s 0", cases[i][1]);
        CHECK_STR(ev(p, js.p), buf_str(&want));
        buf_free(&js);
        buf_free(&want);
    }
    page_free(p);
}

/**
 * Cube maps, smaller levels, parts of textures and drawing into a texture, in WebGL 1.
 * @param b (Browser*)
 * @return (void)
 */
static void test_shapes(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, KIT);
    CHECK_STR(ev(p, "start('webgl') && (prog(one, head + 'uniform samplerCube s;uniform vec3 d;"
                    "void main(){gl_FragColor=textureCube(s,d);}'), got)"),
              S(""));
    CHECK_STR(ev(p, "const C = gl.TEXTURE_CUBE_MAP; texture(C); for (let i = 0; i < 6; i++)"
                    "gl.texImage2D(gl.TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, gl.RGBA, 1, 1, 0,"
                    "gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([i * 40, 1, 2, 255]));"
                    "const d = gl.getUniformLocation(gl.getParameter(gl.CURRENT_PROGRAM), 'd');"
                    "[[1,0,0],[-1,0,0],[0,1,0],[0,-1,0],[0,0,1],[0,0,-1]].map(x => {"
                    "gl.uniform3fv(d, x); return quad().split(',')[0] }).join() + ' ' + "
                    "gl.getError()"),
              S("0,40,80,120,160,200 0"));
    CHECK_STR(ev(p, SHOW "texture(gl.TEXTURE_2D, gl.NEAREST_MIPMAP_NEAREST);"
                         "const red = new Uint8Array(64 * 64 * 4); for (let i = 0; i < red.length;"
                         "i += 4) red.set([(i / 4) % 2 ? 200 : 100, 0, 0, 255], i);"
                         "gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 64, 64, 0, gl.RGBA,"
                         "gl.UNSIGNED_BYTE, red); gl.generateMipmap(gl.TEXTURE_2D);"
                         "gl.viewport(0, 0, 8, 8); const r = (draw(), read(3, 3)); r + ' ' + "
                         "gl.getError()"),
              S("150,0,0,255 0"));
    CHECK_STR(ev(p, "gl.texSubImage2D(gl.TEXTURE_2D, 3, 0, 0, 8, 8, gl.RGBA, gl.UNSIGNED_BYTE,"
                    "new Uint8Array(256).fill(255)); (draw(), read(3, 3)) + ' ' + gl.getError()"),
              S("255,255,255,255 0"));
    CHECK_STR(ev(p, "gl.viewport(0, 0, 64, 64); const t = into(gl.RGBA, gl.RGBA,"
                    "gl.UNSIGNED_BYTE); gl.clearColor(0, 1, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);"
                    "const a = read(1, 1); gl.bindFramebuffer(gl.FRAMEBUFFER, null);"
                    "gl.viewport(0, 0, 64, 64); a + ' ' + quad() + ' ' + gl.getError()"),
              S("0,255,0,255 0,255,0,255 0"));
    CHECK_STR(ev(p, "gl.clearColor(1, 1, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT); texture();"
                    "gl.copyTexImage2D(gl.TEXTURE_2D, 0, gl.RGB, 0, 0, 4, 4, 0);"
                    "gl.clearColor(0, 0, 0, 1); gl.clear(gl.COLOR_BUFFER_BIT);"
                    "const c = quad(); gl.copyTexImage2D(gl.TEXTURE_2D, 0, gl.LUMINANCE, 0, 0, 4,"
                    "4, 0); c + ' ' + quad() + ' ' + gl.getError()"),
              S("255,255,0,255 255,255,255,255 0"));
    page_free(p);
}

/**
 * Sized formats of WebGL 2: each is filled, sampled, and where it can be drawn into, read back.
 * @param b (Browser*)
 * @return (void)
 */
static void test_sized(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, KIT);
    CHECK_STR(ev(p, "start('webgl2') && !!gl.getExtension('EXT_color_buffer_float')"), S("true"));
    CHECK_STR(ev(p,
                 "prog(three, head3 + 'uniform sampler2D s;out vec4 c;void main(){"
                 "c=texture(s,v);}'); const up = (i, f, t, d) => { texture(); gl.texImage2D("
                 "gl.TEXTURE_2D, 0, i, 1, 1, 0, f, t, d); return quad() };"
                 "[up(gl.R8, gl.RED, gl.UNSIGNED_BYTE, new Uint8Array([9])),"
                 "up(gl.RG8, gl.RG, gl.UNSIGNED_BYTE, new Uint8Array([9, 8])),"
                 "up(gl.SRGB8_ALPHA8, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([188,0,255,255])),"
                 "up(gl.RGBA16F, gl.RGBA, gl.FLOAT, new Float32Array([1,0,0,1])),"
                 "up(gl.R11F_G11F_B10F, gl.RGB, gl.FLOAT, new Float32Array([0,1,0])),"
                 "up(gl.RGB9_E5, gl.RGB, gl.FLOAT, new Float32Array([0,0,1])),"
                 "up(gl.RGB10_A2, gl.RGBA, gl.UNSIGNED_INT_2_10_10_10_REV,"
                 "new Uint32Array([0xC00003FF])),"
                 "up(gl.RGBA8_SNORM, gl.RGBA, gl.BYTE, new Int8Array([127,0,0,127]))]"
                 ".join(' ') + ' ' + gl.getError() + got"),
              S("9,0,0,255 9,8,0,255 128,0,255,255 255,0,0,255 0,255,0,255 0,0,255,255 "
                "255,0,0,255 255,0,0,255 0"));
    CHECK_STR(ev(p, "const back = (i, f, t, rf, rt, A, set) => { into(i, f, t); set(); const a ="
                    "new A(4); gl.readPixels(1, 1, 1, 1, rf, rt, a); return a.join() };"
                    "const wipe = (r, g, b, a) => () => { gl.clearColor(r, g, b, a);"
                    "gl.clear(gl.COLOR_BUFFER_BIT) };"
                    "[back(gl.R8, gl.RED, gl.UNSIGNED_BYTE, gl.RGBA, gl.UNSIGNED_BYTE, Uint8Array,"
                    "wipe(1, 1, 1, 1)),"
                    "back(gl.RG16F, gl.RG, gl.HALF_FLOAT, gl.RGBA, gl.FLOAT, Float32Array,"
                    "wipe(.5, 2, 0, 0)),"
                    "back(gl.RGBA32F, gl.RGBA, gl.FLOAT, gl.RGBA, gl.FLOAT, Float32Array,"
                    "wipe(3, -1, .25, 1)),"
                    "back(gl.R11F_G11F_B10F, gl.RGB, gl.FLOAT, gl.RGBA, gl.FLOAT, Float32Array,"
                    "wipe(.5, 4, 1, 1)),"
                    "back(gl.RGBA8UI, gl.RGBA_INTEGER, gl.UNSIGNED_BYTE, gl.RGBA_INTEGER,"
                    "gl.UNSIGNED_INT, Uint32Array, () => gl.clearBufferuiv(gl.COLOR, 0,"
                    "[1, 2, 3, 4])),"
                    "back(gl.RG32I, gl.RG_INTEGER, gl.INT, gl.RGBA_INTEGER, gl.INT, Int32Array,"
                    "() => gl.clearBufferiv(gl.COLOR, 0, [-5, 6, 0, 0])),"
                    "back(gl.RGB10_A2UI, gl.RGBA_INTEGER, gl.UNSIGNED_INT_2_10_10_10_REV,"
                    "gl.RGBA_INTEGER, gl.UNSIGNED_INT, Uint32Array,"
                    "() => gl.clearBufferuiv(gl.COLOR, 0, [1000, 2, 3, 1]))]"
                    ".join(' ') + ' ' + gl.getError()"),
              S("255,0,0,255 0.5,2,0,1 3,-1,0.25,1 0.5,4,1,1 1,2,3,4 -5,6,0,1 1000,2,3,1 0"));
    CHECK_STR(ev(p, "gl.bindFramebuffer(gl.FRAMEBUFFER, null); gl.viewport(0, 0, 64, 64);"
                    "prog(three, head3 + 'uniform mediump sampler2DArray a;uniform mediump "
                    "sampler3D d;out vec4 c;void main(){c=texture(a,vec3(v,1))+"
                    "texture(d,vec3(v,.75));}'); const P = gl.getParameter(gl.CURRENT_PROGRAM);"
                    "gl.uniform1i(gl.getUniformLocation(P, 'd'), 1);"
                    "const fill = (T, x, y) => { texture(T); gl.texStorage3D(T, 1, gl.RGBA8, 1, 1,"
                    "2); gl.texSubImage3D(T, 0, 0, 0, 0, 1, 1, 2, gl.RGBA, gl.UNSIGNED_BYTE,"
                    "new Uint8Array([...x, ...y])) }; fill(gl.TEXTURE_2D_ARRAY, [9,9,9,9],"
                    "[100,0,0,255]); gl.activeTexture(gl.TEXTURE1); fill(gl.TEXTURE_3D, [9,9,9,9],"
                    "[0,50,0,0]); gl.activeTexture(gl.TEXTURE0); quad() + ' ' + gl.getError() + "
                    "got"),
              S("100,50,0,255 0"));
    CHECK_STR(ev(p, "prog(three, head3 + 'uniform highp usampler2D s;out vec4 c;void main(){"
                    "c=vec4(texelFetch(s,ivec2(0),0))/255.;}'); texture(); gl.texImage2D("
                    "gl.TEXTURE_2D, 0, gl.RGBA16UI, 1, 1, 0, gl.RGBA_INTEGER, gl.UNSIGNED_SHORT,"
                    "new Uint16Array([7,6,5,255])); quad() + ' ' + gl.getError() + got"),
              S("7,6,5,255 0"));
    CHECK_STR(ev(p, "prog(three, head3 + 'uniform mediump sampler2D s;out vec4 c;void main(){"
                    "c=texture(s,v);}'); const x = texture(); const q = gl.createSampler();"
                    "gl.samplerParameteri(q, gl.TEXTURE_MIN_FILTER, gl.NEAREST);"
                    "gl.samplerParameteri(q, gl.TEXTURE_MAG_FILTER, gl.NEAREST);"
                    "gl.samplerParameteri(q, gl.TEXTURE_WRAP_S, gl.REPEAT);"
                    "gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, 2, 1, 0, gl.RGBA,"
                    "gl.UNSIGNED_BYTE, new Uint8Array([1,0,0,255, 2,0,0,255]));"
                    "gl.bindSampler(0, q); const n = quad(); gl.bindSampler(0, null);"
                    "n + ' ' + gl.getError()"),
              S("1,0,0,255 0"));
    CHECK_STR(ev(p, "const D = gl.getExtension('WEBGL_compressed_texture_s3tc'); texture();"
                    "gl.compressedTexImage2D(gl.TEXTURE_2D, 0, D.COMPRESSED_RGB_S3TC_DXT1_EXT, 4,"
                    "4, 0, new Uint8Array([0,0xF8,0,0xF8,0,0,0,0])); quad() + ' ' + gl.getError()"),
              S("255,0,0,255 0"));
    CHECK_STR(ev(p, "const depth = texture(); gl.texImage2D(gl.TEXTURE_2D, 0,"
                    "gl.DEPTH24_STENCIL8, 4, 4, 0, gl.DEPTH_STENCIL, gl.UNSIGNED_INT_24_8,"
                    "new Uint32Array(16).fill(0x80000000)); quad().split(',')[0] + ' ' + "
                    "gl.getError()"),
              S("128 0"));
    page_free(p);
}

/**
 * Uniforms, blocks, targets, samples, feedback and queries of WebGL 2.
 * @param b (Browser*)
 * @return (void)
 */
static void test_pipeline(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, KIT);
    CHECK_STR(ev(p, "gl = canvas.getContext('webgl2', { antialias: false }); "
                    "start('webgl2') && (prog(three, head3 + 'uniform float f[3];uniform vec2 "
                    "w[2];uniform mat3 m;uniform mat2x3 n;uniform uint u;out vec4 c;void main(){"
                    "c=vec4(f[2]+w[1].y,m[2][1],n[1][2]+float(u)/255.,1);}'), got)"),
              S(""));
    CHECK_STR(ev(p, "let P = gl.getParameter(gl.CURRENT_PROGRAM); const at = x => "
                    "gl.getUniformLocation(P, x); gl.uniform1fv(at('f'), [0, 0, 20/255]);"
                    "gl.uniform2fv(at('w'), [0, 0, 0, 40/255]); gl.uniformMatrix3fv(at('m'),"
                    "false, [0,0,0, 0,0,0, 0,80/255,0]); gl.uniformMatrix2x3fv(at('n'), false,"
                    "[0,0,0, 0,0,100/255]); gl.uniform1ui(at('u'), 20); quad() + ' ' + "
                    "gl.getError()"),
              S("60,80,120,255 0"));
    CHECK_STR(ev(p, "P = prog(three, head3 + 'layout(std140) uniform B { float a; vec3 b; float "
                    "c[2]; } x; out vec4 o;void main(){o=vec4(x.a,x.b.y,x.c[1],1);}');"
                    "const u = gl.createBuffer(); gl.bindBuffer(gl.UNIFORM_BUFFER, u);"
                    "const d = new Float32Array(16); d[0] = .2; d[5] = .4; d[12] = .6;"
                    "gl.bufferData(gl.UNIFORM_BUFFER, d, gl.STATIC_DRAW); gl.bindBufferBase("
                    "gl.UNIFORM_BUFFER, 3, u); gl.uniformBlockBinding(P, gl.getUniformBlockIndex("
                    "P, 'B'), 3); quad() + ' ' + gl.getError() + got"),
              S("51,102,153,255 0"));
    CHECK_STR(ev(p, "prog('#version 300 es\\nin vec2 p;in uvec2 k;flat out uvec2 q;void main(){"
                    "q=k;gl_Position=vec4(p,0,1);}', '#version 300 es\\nprecision highp float;"
                    "flat in highp uvec2 q;out vec4 o;void main(){o=vec4(vec2(q)/255.,0,1);}');"
                    "gl.vertexAttribI4ui(1, 3, 4, 0, 0); const a = quad();"
                    "const was = gl.getParameter(gl.ARRAY_BUFFER_BINDING);"
                    "gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer()); gl.bufferData("
                    "gl.ARRAY_BUFFER, new Uint8Array([5,6,5,6,5,6,5,6]), gl.STATIC_DRAW);"
                    "gl.vertexAttribIPointer(1, 2, gl.UNSIGNED_BYTE, 0, 0);"
                    "gl.enableVertexAttribArray(1); const c = quad();"
                    "gl.disableVertexAttribArray(1); gl.bindBuffer(gl.ARRAY_BUFFER, was);"
                    "a + ' ' + c + ' ' + gl.getError() + got"),
              S("3,4,0,255 5,6,0,255 0"));
    CHECK_STR(ev(p, "prog(three, head3 + 'layout(location=0) out vec4 a;layout(location=1) out "
                    "vec4 b;void main(){a=vec4(1,0,0,1);b=vec4(0,0,1,1);}');"
                    "const f = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, f);"
                    "const t = [0, 1].map(i => { const x = texture(); gl.texStorage2D("
                    "gl.TEXTURE_2D, 1, gl.RGBA8, 4, 4); gl.framebufferTexture2D(gl.FRAMEBUFFER,"
                    "gl.COLOR_ATTACHMENT0 + i, gl.TEXTURE_2D, x, 0); return x });"
                    "gl.drawBuffers([gl.COLOR_ATTACHMENT0, gl.COLOR_ATTACHMENT1]);"
                    "gl.viewport(0, 0, 4, 4); draw(); const seen = [0, 1].map(i => {"
                    "gl.readBuffer(gl.COLOR_ATTACHMENT0 + i); return read(1, 1) });"
                    "gl.bindFramebuffer(gl.FRAMEBUFFER, null); gl.viewport(0, 0, 64, 64);"
                    "seen.join(' ') + ' ' + gl.getError() + got"),
              S("255,0,0,255 0,0,255,255 0"));
    CHECK_STR(ev(p, "prog(three, head3 + 'layout(location=0) out vec4 a;layout(location=1) out "
                    "vec4 b;void main(){a=vec4(1,0,0,1);b=vec4(0,0,1,.4);}');"
                    "const g = gl.createFramebuffer(); gl.bindFramebuffer(gl.FRAMEBUFFER, g);"
                    "[gl.RGB8, gl.RGBA8].forEach((format, i) => { const x = texture();"
                    "gl.texStorage2D(gl.TEXTURE_2D, 1, format, 4, 4); gl.framebufferTexture2D("
                    "gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0 + i, gl.TEXTURE_2D, x, 0) });"
                    "gl.drawBuffers([gl.COLOR_ATTACHMENT0, gl.COLOR_ATTACHMENT1]);"
                    "gl.viewport(0, 0, 4, 4); draw(); gl.readBuffer(gl.COLOR_ATTACHMENT1);"
                    "const alpha = read(1, 1); gl.bindFramebuffer(gl.FRAMEBUFFER, null);"
                    "gl.viewport(0, 0, 64, 64); alpha + ' ' + gl.getError() + got"),
              S("0,0,255,102 0"));
    CHECK_STR(ev(p, "const many = gl.createFramebuffer(), flat = gl.createFramebuffer(), r = "
                    "gl.createRenderbuffer(), o = gl.createRenderbuffer();"
                    "gl.bindRenderbuffer(gl.RENDERBUFFER, r); gl.renderbufferStorageMultisample("
                    "gl.RENDERBUFFER, 4, gl.RGBA8, 4, 4); gl.bindFramebuffer(gl.FRAMEBUFFER,"
                    "many); gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0,"
                    "gl.RENDERBUFFER, r); gl.clearColor(0, 1, 1, 1); gl.clear("
                    "gl.COLOR_BUFFER_BIT); gl.bindRenderbuffer(gl.RENDERBUFFER, o);"
                    "gl.renderbufferStorage(gl.RENDERBUFFER, gl.RGBA8, 8, 8);"
                    "gl.bindFramebuffer(gl.FRAMEBUFFER, flat); gl.framebufferRenderbuffer("
                    "gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.RENDERBUFFER, o);"
                    "gl.bindFramebuffer(gl.READ_FRAMEBUFFER, many); gl.blitFramebuffer(0, 0, 4, 4,"
                    "0, 0, 4, 4, gl.COLOR_BUFFER_BIT, gl.NEAREST); gl.bindFramebuffer("
                    "gl.FRAMEBUFFER, flat); const m = read(2, 2);"
                    "gl.bindFramebuffer(gl.DRAW_FRAMEBUFFER, null); gl.blitFramebuffer(0, 0, 4, 4,"
                    "0, 0, 64, 64, gl.COLOR_BUFFER_BIT, gl.LINEAR); gl.bindFramebuffer("
                    "gl.FRAMEBUFFER, null); m + ' ' + read(30, 30) + ' ' + gl.getError()"),
              S("0,255,255,255 0,255,255,255 0"));
    CHECK_STR(ev(p, "prog('#version 300 es\\nin vec2 p;out float d;void main(){d=p.x*2.+p.y;"
                    "gl_Position=vec4(p,0,1);}', head3.replace('in vec2 v;', '') + 'out vec4 o;"
                    "void main(){o=vec4(1);}', ['d']); const out = gl.createBuffer(), T = "
                    "gl.TRANSFORM_FEEDBACK_BUFFER; gl.bindBufferBase(T, 0, out);"
                    "gl.bufferData(T, 16, gl.STATIC_READ); gl.beginTransformFeedback(gl.POINTS);"
                    "gl.drawArrays(gl.POINTS, 0, 4); gl.endTransformFeedback();"
                    "gl.bindBufferBase(T, 0, null); gl.bindBuffer(gl.COPY_READ_BUFFER, out);"
                    "const v = new Float32Array(4); gl.getBufferSubData(gl.COPY_READ_BUFFER, 0, v);"
                    "const to = gl.createBuffer(); gl.bindBuffer(gl.COPY_WRITE_BUFFER, to);"
                    "gl.bufferData(gl.COPY_WRITE_BUFFER, 16, gl.STATIC_READ); gl.copyBufferSubData("
                    "gl.COPY_READ_BUFFER, gl.COPY_WRITE_BUFFER, 4, 0, 12); const w = new "
                    "Float32Array(3); gl.getBufferSubData(gl.COPY_WRITE_BUFFER, 0, w);"
                    "v.join() + ' ' + w.join() + ' ' + gl.getError() + got"),
              S("-3,1,-1,3 1,-1,3 0"));
    CHECK_STR(ev(p, "prog(three, head3 + 'out vec4 o;void main(){o=vec4(1);}');"
                    "const q = gl.createQuery(), none = gl.createQuery();"
                    "gl.beginQuery(gl.ANY_SAMPLES_PASSED, q); draw(); gl.endQuery("
                    "gl.ANY_SAMPLES_PASSED); gl.enable(gl.SCISSOR_TEST); gl.scissor(0, 0, 0, 0);"
                    "gl.beginQuery(gl.ANY_SAMPLES_PASSED, none); draw(); gl.endQuery("
                    "gl.ANY_SAMPLES_PASSED); gl.disable(gl.SCISSOR_TEST); globalThis.asked = [q,"
                    "none]; gl.flush()"),
              S("undefined"));
    CHECK(until(p, "asked.every(x => gl.getQueryParameter(x, gl.QUERY_RESULT_AVAILABLE))", 3000));
    CHECK_STR(ev(p, "asked.map(x => gl.getQueryParameter(x, gl.QUERY_RESULT)).join()"), S("1,0"));
    page_free(p);
}

/**
 * Blending, depth, stencil and culling, and indices of bytes and fans.
 * @param b (Browser*)
 * @return (void)
 */
static void test_state(Browser* b) {
    Page* p = open_lab(b, "open.localhost");
    ev(p, KIT);
    CHECK_STR(ev(p, "gl = canvas.getContext('webgl', { stencil: true }); start('webgl') && "
                    "(prog('attribute vec2 p;uniform float z;void main(){gl_Position="
                    "vec4(p,z,1);}', 'precision mediump float;uniform vec4 c;void main(){"
                    "gl_FragColor=c;}'), got)"),
              S(""));
    CHECK_STR(ev(p, "const P = gl.getParameter(gl.CURRENT_PROGRAM), C = gl.getUniformLocation(P,"
                    "'c'), Z = gl.getUniformLocation(P, 'z'); const paint = (z, ...c) => {"
                    "gl.uniform1f(Z, z); gl.uniform4f(C, ...c); draw() };"
                    "paint(0, 1, 0, 0, 1); gl.enable(gl.BLEND); gl.blendFunc(gl.ONE, gl.ONE);"
                    "paint(0, 0, 1, 0, 1); gl.disable(gl.BLEND); const a = read(5, 5);"
                    "gl.enable(gl.DEPTH_TEST); gl.clear(gl.DEPTH_BUFFER_BIT); paint(-.5, 0, 0, 1,"
                    "1); paint(.5, 1, 1, 1, 1); const d = read(5, 5); gl.disable(gl.DEPTH_TEST);"
                    "gl.enable(gl.STENCIL_TEST); gl.clear(gl.STENCIL_BUFFER_BIT);"
                    "gl.stencilFunc(gl.EQUAL, 1, 255); paint(0, 1, 0, 1, 1); const s = read(5, 5);"
                    "gl.disable(gl.STENCIL_TEST); gl.enable(gl.CULL_FACE); gl.cullFace(gl.FRONT);"
                    "gl.drawArrays(gl.TRIANGLES, 0, 3); const k = read(5, 5);"
                    "gl.disable(gl.CULL_FACE); gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER,"
                    "gl.createBuffer()); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, new Uint8Array("
                    "[0,1,3,2]), gl.STATIC_DRAW); gl.uniform4f(C, 1, 1, 0, 1);"
                    "gl.drawElements(gl.TRIANGLE_FAN, 4, gl.UNSIGNED_BYTE, 0);"
                    "[a, d, s, k, read(60, 60)].join(' ') + ' ' + gl.getError()"),
              S("255,255,0,255 0,0,255,255 0,0,255,255 0,0,255,255 255,255,0,255 0"));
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
    Buf video = {0};
    make_file(&video, MAKE_MP4, 50);
    srv_binary = buf_str(&video);
    srv_start(routes);
    media_set_platform(&fake);
    media_set_silent(true);
    fake_native = &fake_native;
    Browser* b  = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    test_picture(b);
    test_still(b);
    test_discreet(b);
    test_multi(b);
    test_layers(b);
    test_smooth(b);
    test_video(b);
    test_loss(b);
    test_capture(b);
    test_far_rows(b);
    test_many(b);
    test_reentry(b);
    test_stray(b);
    test_random(b);
    test_formats(b);
    test_shapes(b);
    test_sized(b);
    test_pipeline(b);
    test_state(b);
    static void (*const heavy[])(Browser*) = {test_slow, test_last_frame};
#ifdef __APPLE__
    for (size_t i = 0; i < ARRAY_LEN(heavy); i++)
        heavy[i](b);
#else
    UNUSED(heavy);
#endif
    browser_free(b);
    buf_free(&video);
    TEST_DONE();
}
