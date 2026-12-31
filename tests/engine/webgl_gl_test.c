#include "../sandbox/children.h"
#include "webgpu_lab.h"

#define LAB                                                                                        \
    "<body style='margin:0'><canvas id=c width=64 height=64></canvas><script>"                     \
    "const canvas = document.getElementById('c');"                                                 \
    "const gl = canvas.getContext('webgl', {antialias: false, depth: false, stencil: false});"     \
    "function ready() { return !!gl; }"                                                            \
    "function cleared() { if (!gl) return 'none'; gl.clearColor(1, 0, 0, 1);"                      \
    "gl.clear(gl.COLOR_BUFFER_BIT); const a = new Uint8Array(4);"                                  \
    "gl.readPixels(5, 5, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, a); return a.join(); }"                  \
    "function drawn() { if (!gl) return 'none'; const p = gl.createProgram();"                     \
    "const add = (t, s) => { const x = gl.createShader(t); gl.shaderSource(x, s);"                 \
    "gl.compileShader(x); gl.attachShader(p, x); };"                                               \
    "add(gl.VERTEX_SHADER, 'attribute vec2 p;void main(){gl_Position=vec4(p,0,1);}');"             \
    "add(gl.FRAGMENT_SHADER, 'precision mediump float;uniform vec4 c;"                             \
    "void main(){gl_FragColor=c;}'); gl.linkProgram(p); gl.useProgram(p);"                         \
    "gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer());"                                           \
    "gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1,-1,1,-1,-1,1]), gl.STATIC_DRAW);"         \
    "gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);"          \
    "gl.uniform4f(gl.getUniformLocation(p, 'c'), 0, 1, 1, 1); gl.clearColor(1, 0, 0, 1);"          \
    "gl.clear(gl.COLOR_BUFFER_BIT); gl.drawArrays(gl.TRIANGLES, 0, 3);"                            \
    "const a = new Uint8Array(4), b = new Uint8Array(4);"                                          \
    "gl.readPixels(5, 5, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, a);"                                     \
    "gl.readPixels(60, 60, 1, 1, gl.RGBA, gl.UNSIGNED_BYTE, b);"                                   \
    "return a.join() + ' ' + b.join(); }"                                                          \
    "</script>"

static const Route routes[] = {{"/", "text/html", LAB, 0, 0, NULL, 0}, {0}};

/**
 * Run the test.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    UNUSED(argc);
    use_program(argv[0], "browser-child");
    srv_start(routes);
    Browser* b = browser_new(&(BrowserConfig){.insecure_test_mode = true});
    Page* p    = open_lab(b, "open.localhost");
    CHECK_STR(ev(p, "String(ready())"), S("true"));
    CHECK_STR(ev(p, "cleared()"), S("255,0,0,255"));
    CHECK_STR(ev(p, "drawn()"), S("0,255,255,255 255,0,0,255"));
    page_free(p);
    browser_free(b);
    TEST_DONE();
}
