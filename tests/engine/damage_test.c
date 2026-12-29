#include "input_page.h"
#include "os.h"
#include "image.h"
#include "css.h"
#include "layout.h"
#include "paint.h"

enum { RING = 3, VIEW_W = 420, VIEW_H = 320 };

typedef struct Ring {
    Surface* s[RING];
    CanvasSum shown[RING];
    Surface* full;
    int cur, w, h;
} Ring;

typedef struct Tally {
    int same, part, whole;
    int moved;
    f64 px;
} Tally;

static u32 g_seed;

/**
 * Return a random number below n.
 * @param n (int)
 * @return (int)
 */
static int rnd(int n) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return (int)((g_seed >> 8) % (u32)n);
}

/**
 * Make the surfaces for the size the page has now, dropping the old ones.
 * @param r (Ring*)
 * @return (void)
 */
static void ring_size(Ring* r) {
    f32 w, h, dpr;
    page_viewport(P, &w, &h, &dpr);
    for (int i = 0; i < RING; i++) {
        surface_free(r->s[i]);
        canvas_sum_free(&r->shown[i]);
        r->s[i] = NULL;
    }
    surface_free(r->full);
    r->w    = (int)lroundf(w * dpr);
    r->h    = (int)lroundf(h * dpr);
    r->full = surface_new(r->w, r->h);
    r->cur  = 0;
}

/**
 * Free the surfaces of a ring.
 * @param r (Ring*)
 * @return (void)
 */
static void ring_free(Ring* r) {
    for (int i = 0; i < RING; i++) {
        surface_free(r->s[i]);
        canvas_sum_free(&r->shown[i]);
    }
    surface_free(r->full);
}

/**
 * Save a picture when SHOTS names a directory.
 * @param s (const Surface*)
 * @param name (const char*)
 * @return (void)
 */
static void save(const Surface* s, const char* name) {
    const char* dir = getenv("SHOTS");
    if (!dir)
        return;
    Buf b = {0}, path = {0};
    png_encode(s, &b);
    buf_printf(&path, "%s/%s.png", dir, name);
    buf_putc(&path, 0);
    file_write(path.p, buf_str(&b));
    buf_free(&b);
    buf_free(&path);
}

static int g_near = 1;
static bool g_keep;

/**
 * Return the most by which a channel of two pixels differs.
 * @param a (u32)
 * @param b (u32)
 * @return (int)
 */
static int apart(u32 a, u32 b) {
    int most = 0;
    for (int k = 0; k < 32; k += 8)
        most = MAX(most, abs((int)(a >> k & 255) - (int)(b >> k & 255)));
    return most;
}

/**
 * Compare two surfaces of one size; prints where they differ.
 * @param a (const Surface*)
 * @param b (const Surface*)
 * @param what (const char*)
 * @return (bool)
 */
static bool same_pixels(const Surface* a, const Surface* b, const char* what) {
    int x0 = a->w, y0 = a->h, x1 = -1, y1 = -1, n = 0, most = 0;
    for (int y = 0; y < a->h; y++) {
        const u32 *p = a->px + (size_t)y * (size_t)a->stride,
                  *q = b->px + (size_t)y * (size_t)b->stride;
        if (!memcmp(p, q, (size_t)a->w * 4))
            continue;
        for (int x = 0; x < a->w; x++)
            if (p[x] != q[x] && apart(p[x], q[x]) > g_near) {
                most = MAX(most, apart(p[x], q[x]));
                if (!n)
                    fprintf(stderr, "%d,%d is %08x, not %08x\n", x, y, p[x], q[x]);
                n++;
                x0 = MIN(x0, x);
                x1 = MAX(x1, x);
                y0 = MIN(y0, y);
                y1 = MAX(y1, y);
            }
    }
    if (n)
        fprintf(stderr, "%s: %d pixels differ by up to %d within %d,%d %dx%d\n", what, n, most, x0,
                y0, x1 - x0 + 1, y1 - y0 + 1);
    return !n;
}

/**
 * Find out what the page shows; mostly also when it holds that this is not worth it at the moment.
 * @param w (int)
 * @param h (int)
 * @return (const CanvasSum*)
 */
static const CanvasSum* look(int w, int h) {
    const CanvasSum* now = page_sum(P, w, h);
    for (int i = rnd(8) ? 40 : 0; i && !now; i--)
        now = page_sum(P, w, h);
    return now;
}

/**
 * Bring the ring up to date with the page as a window does, and tally how much that painted.
 * @param r (Ring*)
 * @param t (Tally*)
 * @return (const Surface*) what is on the screen now
 */
static const Surface* show(Ring* r, Tally* t) {
    const CanvasSum* now = look(r->w, r->h);
    if (now && r->s[r->cur] && canvas_sum_eq(&r->shown[r->cur], now)) {
        t->same++;
        return r->s[r->cur];
    }
    const int before = r->cur;
    r->cur           = (r->cur + 1 + (rnd(8) == 0)) % RING;
    if (!r->s[r->cur])
        r->s[r->cur] = surface_new(r->w, r->h);
    Rect d[CANVAS_SUM_RECTS];
    const int n = now ? canvas_sum_diff(&r->shown[r->cur], now, d) : 0;
    f64 part    = now ? 0 : 1;
    for (int i = 0; i < n; i++)
        part += (f64)d[i].w * (f64)d[i].h / (r->w * r->h);
    t->px += part;
    if (part < 1)
        t->part++;
    else
        t->whole++;
    if (r->s[before] &&
        page_paint_moved(P, r->s[r->cur], &r->shown[r->cur], r->s[before], &r->shown[before]))
        t->moved++;
    else
        page_paint_over(P, r->s[r->cur], &r->shown[r->cur]);
    return r->s[r->cur];
}

/**
 * Paint a random part of the page over a surface that shows it already: nothing may change.
 * @param s (Surface*)
 * @return (bool)
 */
static bool again(Surface* s) {
    const CanvasSum* now = look(s->w, s->h);
    if (!now)
        return true;
    CanvasSum was = {0};
    canvas_sum_copy(&was, now);
    const int x = rnd(was.nx), y = rnd(was.ny), nx = 1 + rnd(4), ny = 1 + rnd(3);
    for (int j = y; j < MIN(y + ny, was.ny); j++)
        for (int i = x; i < MIN(x + nx, was.nx); i++)
            was.tiles[j * was.nx + i]++;
    Rect d[CANVAS_SUM_RECTS];
    const int n = canvas_sum_diff(&was, now, d);
    if (!g_keep)
        paint_kept_trim(INFINITY);
    page_paint_over(P, s, &was);
    canvas_sum_free(&was);
    Surface* whole = surface_new(s->w, s->h);
    CanvasSum none = {0};
    paint_kept_trim(INFINITY);
    page_paint_over(P, whole, &none);
    canvas_sum_free(&none);
    const bool ok = same_pixels(s, whole, "painted again");
    if (!ok) {
        fprintf(stderr, "tiles %d,%d %dx%d: %d painted, the first %g,%g %gx%g\n", x, y, nx, ny, n,
                (f64)d[0].x, (f64)d[0].y, (f64)d[0].w, (f64)d[0].h);
        save(s, "again");
        save(whole, "again-whole");
    }
    surface_free(whole);
    return ok;
}

/**
 * Let ms pass and have the page do what is due by then, its next frame included.
 * @param ms (int)
 * @return (void)
 */
static void pass(int ms) {
    os_sleep(ms);
    page_run(P, 1);
    page_update_rendering(P);
}

static const char STYLE[] =
    "<style>"
    "@keyframes pulse { 0% { transform: scale(1); opacity: 1 } 50% { transform: scale(2); opacity: "
    ".4 } }"
    "@keyframes slide { to { transform: translateX(60px) } }"
    "@keyframes hue { to { background-color: #c40 } }"
    "@keyframes spin { to { rotate: 360deg } }"
    "body { background: linear-gradient(#fff, #cde) }"
    "#p div, #p span { transition: opacity .1s }"
    "i:hover, div:hover { outline: 2px solid red }"
    ".b { position: absolute; width: 60px; height: 44px; font: 13px Helvetica }"
    "</style>";

static const char BOXES[] =
    "<div id=p style='position:relative;height:900px'>"
    "<p id=a style='width:300px'>Some <b>text</b> that <i>wraps</i> over a few lines, with <u>marks"
    "</u> and <a href=x>links</a>.</p>"
    "<div class=b id=b style='left:310px;top:8px;background:#fc0;border-radius:9px;box-shadow:0 "
    "3px "
    "8px #0008'>round</div>"
    "<div class=b id=c style='left:20px;top:80px;background:radial-gradient(#fff,#06c);animation:"
    "pulse 1.2s infinite'></div>"
    "<div class=b id=d style='left:100px;top:80px;background:conic-gradient(red,lime,blue,red)'></"
    "div>"
    "<div class=b id=e style='left:180px;top:80px;background:repeating-linear-gradient(30deg,#fff "
    "0 4px,#08a 4px 8px);opacity:.7'></div>"
    "<div class=b id=f style='left:260px;top:80px;filter:blur(3px);background:#484'>blur</div>"
    "<div class=b id=g style='left:330px;top:90px;filter:drop-shadow(4px 4px 3px #000a);color:"
    "#a00;font-size:22px'>drop</div>"
    "<div class=b id=h style='left:60px;top:110px;backdrop-filter:blur(4px);background:#fff4;"
    "border:1px solid #333'>glass</div>"
    "<div class=b id=i style='left:20px;top:150px;background:#0a8;clip-path:circle(40%);animation:"
    "hue 2s infinite alternate'></div>"
    "<div class=b id=j style='left:100px;top:150px;background:#90c;mask-image:linear-gradient("
    "#000,#0000)'></div>"
    "<div class=b id=k style='left:180px;top:150px;mix-blend-mode:multiply;background:#fa0'>mix</"
    "div>"
    "<div class=b id=l style='left:260px;top:150px;transform:rotate(20deg);border:3px dashed #333'>"
    "<i id=m>turned</i></div>"
    "<div class=b id=n style='left:330px;top:150px;overflow:hidden;border-radius:50%;background:"
    "#ddd'><div id=o style='width:90px;height:20px;background:#d33'>clip</div></div>"
    "<div id=q style='position:absolute;left:10px;top:220px;width:130px;height:80px;overflow:auto;"
    "border:1px solid'><div id=r style='height:300px;width:200px;background:linear-gradient(90deg,"
    "#eee,#99f)'>scroll<br>me<br>and<br>me<br>on</div></div>"
    "<div class=b id=s style='left:160px;top:230px;perspective:200px'><div id=t style='width:60px;"
    "height:44px;background:#36c;transform:rotateY(40deg)'>deep</div></div>"
    "<div class=b id=u style='left:240px;top:230px;column-count:2;width:150px;font-size:9px'>one "
    "two three four five six seven eight nine ten eleven twelve</div>"
    "<div class=b id=v style='position:fixed;left:350px;top:270px;background:#222;color:#fff'>"
    "fixed</div>"
    "<div id=w style='position:absolute;top:310px;width:300px'><div id=x style='position:sticky;"
    "top:4px;background:#ffc'>sticky</div><div style='height:300px;border-left:4px double #a0a'>"
    "</div></div></div>";

static const char IMAGES[] =
    "<div id=p style='position:relative;height:700px'>"
    "<svg id=a class=b style='left:8px;top:8px;width:90px;height:70px' viewBox='0 0 90 70'><defs>"
    "<linearGradient id=lg><stop stop-color=red /><stop offset=1 stop-color=blue "
    "/></linearGradient><pattern id=pt width=7 height=7 patternUnits=userSpaceOnUse><circle cx=3 "
    "cy=3 r=2 fill=green /></pattern><filter id=fl><feGaussianBlur stdDeviation=2 /></filter></"
    "defs><rect id=b width=40 height=30 fill='url(#lg)' /><circle id=c cx=60 cy=30 r=22 fill="
    "'url(#pt)' stroke=black /><path id=d d='M5 60 Q40 20 85 65' fill=none stroke=#c0c "
    "stroke-width=3 stroke-dasharray='6 3' /><text id=e x=10 y=50 filter='url(#fl)'>svg</text>"
    "</svg>"
    "<canvas id=f class=b style='left:110px;top:8px;width:80px;height:60px' width=100 height=75>"
    "</canvas>"
    "<img id=g class=b style='left:200px;top:8px' src=\"data:image/svg+xml,<svg "
    "xmlns='http://www.w3.org/2000/svg' viewBox='0 0 20 20'><circle cx='10' cy='10' r='9' "
    "fill='teal'/></svg>\">"
    "<div id=h class=b style=\"left:280px;top:8px;width:110px;height:90px;background:url(&quot;"
    "data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='17' height='13'><path "
    "d='M0 0L17 13' stroke='purple'/></svg>&quot;) #eee\">tiles</div>"
    "<div id=i class=b style='left:8px;top:90px;width:110px;height:70px;background:linear-gradient("
    "45deg,#fff,#f60) 3px 2px/11.3px 9.7px'></div>"
    "<div id=j class=b style='left:130px;top:90px;width:100px;height:70px;background:linear-"
    "gradient(#0003 1px,#0000 1px) 0 0/10px 10px,#efe'>grid</div>"
    "<iframe id=k class=b style='left:240px;top:110px;width:150px;height:90px' srcdoc=\"<body "
    "style='background:#ffe'><div style='width:20px;height:20px;background:#07c;animation:x 1s "
    "infinite alternate'></div>inside<style>@keyframes x{to{margin-left:90px}}</style>\"></iframe>"
    "<input id=l class=b style='left:8px;top:170px;width:120px;height:22px' value='typed text'>"
    "<textarea id=m class=b style='left:8px;top:200px;width:120px;height:60px'>some lines\nof "
    "text\nto edit\nand scroll\nfor long</textarea>"
    "<input id=n type=range class=b style='left:140px;top:170px;width:90px;height:20px'>"
    "<input id=o type=checkbox class=b style='left:140px;top:200px;width:16px;height:16px'>"
    "<progress value=.4 id=q class=b style='left:170px;top:200px;height:12px'></progress>"
    "<div id=r class=b style='left:250px;top:220px;width:130px;height:80px;column-count:2;"
    "column-rule:1px solid red;background:#fff'>in columns the text goes on at the top of the "
    "next one</div>"
    "<div id=s class=b style='left:140px;top:230px;animation:spin 3s linear infinite;border:4px "
    "ridge #8ac'><div id=t style='background:#fcc;height:12px;box-shadow:inset 0 0 4px #000'></"
    "div></div>"
    "<div id=u class=b style='left:20px;top:280px;width:300px;text-shadow:1px 2px 3px #0008;"
    "font-size:28px;-webkit-text-stroke:1px #084;color:#cf9'>Outlined</div>"
    "</div>";

static const char FAR[] =
    "<div id=p style='position:relative;height:700px'>"
    "<svg id=a class=b style='left:200px;top:20px;width:12px;height:9px;overflow:visible'>"
    "<path id=b d='M6 4L-190 90L150 260' fill=none stroke=#06c stroke-width=5 /></svg>"
    "<div id=c class=b style='left:8px;top:4px;text-shadow:120px 190px 3px #c00'>shadow</div>"
    "<div id=d class=b style='left:100px;top:4px;text-decoration:underline 4px green;"
    "text-underline-offset:140px'>deep <span id=e>line</span></div>"
    "<div id=f class=b style='left:20px;top:200px;-webkit-text-stroke:50px #0a04'>fat</div>"
    "<div id=g class=b style='left:300px;top:170px'>Z\u0301\u0302\u0303\u0304\u0306\u0307\u0308"
    "\u030a\u030b\u030c\u0301\u0302\u0303\u0304\u0306\u0307\u0308\u030a\u030b\u030c</div>"
    "<div id=h class=b style='left:150px;top:90px;width:200px'>by <img id=i style='width:30px;"
    "height:170px;background:#fd8'> it</div>"
    "<div id=j class=b style='left:20px;top:110px;writing-mode:vertical-rl;font-size:24px'>down"
    "</div>"
    "<div id=m class=b style='left:240px;top:250px;width:50px;height:30px;columns:2;gap:40px;"
    "column-rule:3px solid #c0c'>more columns than there is room for in it</div>"
    "<table id=n class=b style='left:60px;top:300px;border-collapse:collapse;width:auto;height:"
    "auto'><tr><td style='border:50px dotted #06c'>t</table>"
    "<div id=k class=b style='left:0;top:0;width:9px;height:9px;background:#e0a;animation:over 1.1s"
    " infinite'></div>"
    "<div id=l class=b style='left:0;top:0;width:14px;height:5px;background:#0ae;animation:over 3s "
    "infinite'></div>"
    "<style>@keyframes over { 30% { transform: translate(380px, 40px) } 50% { transform: "
    "translate(60px, 290px) } 80% { transform: translate(300px, 300px) } }</style></div>";

static const char* const OUT[] = {
    "<table style='border-collapse:collapse;border:40px solid #08a8;margin:60px'><tr><td "
    "style='border:60px dotted red'>a<td style='border:10px double blue'>b</table>",
    "<table style='display:flex;border-collapse:collapse;margin:60px'><tr><td style='border:50px "
    "dotted red'>loose</table><div style='display:table-cell;border:30px solid #08a;"
    "border-collapse:collapse'>cell</div>",
    "<ul style='margin-left:200px;font-size:40px;list-style:decimal-leading-zero'>"
    "<li value=123456789>marker<li style='list-style-type:\"=======>\"'>s</ul>",
    "<p style='margin:150px'>x <span style='outline:50px solid #0808;outline-offset:30px'>inline "
    "<b style='outline:4px dashed red;outline-offset:70px'>b</b></span> <a style='box-shadow:90px "
    "60px 5px red;border:30px ridge blue'>z</a></p>",
    "<p style='margin:100px;font-size:30px;line-height:10px'>x<ruby>base<rt style='font-size:"
    "70px'>over</ruby> <span style='text-emphasis:filled sesame red;font-size:50px'>dots</span>",
    "<div style='position:absolute;left:200px;top:150px;width:50px;rotate:33deg;columns:2;gap:40px;"
    "column-rule:6px dashed red;height:30px'>a lot of columns come out of this one here</div>"
    "<div style='margin:90px;width:60px;height:5px;border-left:60px dotted red'></div>",
    "<style>p::first-letter{font-size:120px;text-shadow:50px -60px 2px #0a0}p::first-line{"
    "text-decoration:underline wavy 6px red;text-underline-offset:60px}</style><p style='margin:"
    "150px 40px;line-height:.4'>Letter first and lines <sub style='font-size:60px'>sub</sub>",
    "<div style='margin:120px;width:60px;height:40px;border:20px solid;border-image:"
    "linear-gradient(red,blue) 30 / 30px / 70px'></div><div style='width:50px;clip-path:polygon("
    "-100px -50px,300px 0,100% 200px);box-shadow:0 0 0 90px #00f4;margin-left:200px'>c</div>",
    "<div style='width:300px;height:200px;background:repeating-linear-gradient(30deg,#08a 0 9px,"
    "#fc0 9px 18px)'></div><div style='position:absolute;left:30px;top:30px;width:150px;height:"
    "120px;filter:saturate(3) "
    "blur(1px);backdrop-filter:blur(4px);clip-path:circle(30%)'></div><div "
    "style='position:absolute;left:30px;top:80px;width:200px;height:90px;background:red'></div>",
    "<div style='position:absolute;left:150px;top:140px;transform:perspective(200px) rotateX(50deg)"
    ";transform-style:preserve-3d;width:90px;height:90px;background:#0c8'><div style='transform:"
    "translateZ(70px) rotateY(50deg);width:200px;text-shadow:50px 50px red'>deep text</div></div>",
    "over <div style='columns:2;column-gap:0;width:100px;background:red'><div style='height:200px;"
    "background:green;box-shadow:0 0 0 9px blue'><div style='column-span:all'></div></div></div>",
    "<div style='margin:50px 40px;width:66px;height:150px;border:20px solid green;border-shape:"
    "polygon(0% 0%,100% 100%,100% 0%,0% 100%) border-box;outline:3px solid red;box-shadow:0 0 0 "
    "4px #08a'></div>",
    "<style>input,select,button,meter,progress,textarea{width:9px;height:5px;margin:13px}.t *{"
    "height:3px;width:70px}</style><input type=range><input type=checkbox checked><input "
    "type=radio "
    "checked><input type=color><input type=date><input type=number value=5><input value=text>"
    "<input type=file><button>button</button><select><option>one</select><select size=3><option "
    "selected>one<option>two</select><meter value=.5></meter><progress value=.4></progress>"
    "<progress></progress><textarea>text</textarea><p class=t><input type=range><input type="
    "checkbox checked><input type=radio checked><input type=color><input type=file><select><option>"
    "one</select><meter value=.5></meter><progress value=.4></progress><button>button</button>",
    "<style>body{height:75px;margin:0}</style><div style='margin:90px;width:200px;height:150px;"
    "background:#08a;mask:linear-gradient(45deg,#000,#0000) no-clip 9px 7px/13.3px 80px'></div>",
};

static const char SCRIPT[] =
    "<script>const c = $('f') && $('f').getContext && $('f').getContext('2d');"
    "function ink(x, y, h) { if (c) { c.fillStyle = 'hsl(' + h + ' 90% 50%)'; c.fillRect(x, y, 23, "
    "17); c.fillText('ink', y, x); } }"
    "const vector = `url(\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='23' "
    "height='19'><path d='M2 3L20 9L6 17Z' fill='teal'/></svg>\")`;"
    "function style(i, k, v) { const e = $(i); if (e) e.style.setProperty(k, v.replace('VECTOR', "
    "vector)); }"
    "function tree(i, n) { const e = $(i); if (!e) return; if (n < 2) { const k = "
    "document.createElement('span'); k.textContent = 'new' + n; k.className = 'new'; e.append(k); }"
    "else if (n < 4) document.querySelector('.new')?.remove();"
    "else if (n < 5) e.hidden = !e.hidden; else e.parentNode.append(e); }</script>";

static const struct {
    const char *prop, *v[6];
} CHANGES[] = {
    {"left", {"3px", "50px", "120.5px", "200px", "333px", "-20px"}},
    {"top", {"0", "40px", "99.3px", "180px", "260px", "500px"}},
    {"width", {"20px", "64px", "101px", "160px", "33.3%", "auto"}},
    {"color", {"red", "#333", "#08f8", "white", "green", ""}},
    {"background-color", {"#fff", "#0808", "gold", "transparent", "#123", ""}},
    {"background-image",
     {"none", "linear-gradient(red,#00f8)", "radial-gradient(#fff,#a0a)",
      "conic-gradient(#000,#fff)", "", ""}},
    {"background-size", {"7px 5px", "auto", "33px 21px", "12.7px", "cover", "50% 25%"}},
    {"background-position", {"0 0", "3px 4px", "2.4px 1.1px", "right bottom", "50% 50%", ""}},
    {"background-repeat", {"repeat", "no-repeat", "space", "round", "repeat-x", ""}},
    {"opacity", {"1", ".5", ".99", "0", ".2", ""}},
    {"transform",
     {"none", "rotate(30deg)", "scale(1.4)", "translate(12.5px,-7px)",
      "perspective(200px) rotateX(40deg)", "skewX(20deg)"}},
    {"scale", {"none", "1.1", ".5", "2 1", "0", "1 1 2"}},
    {"filter",
     {"none", "blur(2px)", "drop-shadow(5px 5px 4px #00f)", "invert(1)",
      "hue-rotate("
      "90deg)",
      "saturate(3) blur(1px)"}},
    {"backdrop-filter", {"none", "blur(3px)", "invert(1)", "none", "", "grayscale(1)"}},
    {"mix-blend-mode", {"normal", "multiply", "screen", "difference", "normal", ""}},
    {"box-shadow",
     {"none", "0 0 9px red", "6px 6px 0 #0006", "inset 0 0 6px #000",
      "0 9px 20px "
      "-4px #000",
      ""}},
    {"text-shadow", {"none", "1px 1px 2px #000", "9px 0 0 red", "0 0 8px #08f", "", ""}},
    {"border-radius", {"0", "8px", "50%", "20px 0", "3px", ""}},
    {"border", {"0", "1px solid red", "5px dotted #48c", "4px double #333", "2px groove #aaa", ""}},
    {"outline", {"none", "3px solid blue", "1px dashed", "4px double red", "", ""}},
    {"clip-path",
     {"none", "circle(30%)", "inset(4px 9px round 5px)",
      "polygon(0 0,100% 0,50% "
      "100%)",
      "", "none"}},
    {"mask-image",
     {"none", "linear-gradient(90deg,#000,#0000)",
      "radial-gradient(#000 40%,#0000 "
      "60%)",
      "none", "", ""}},
    {"overflow", {"visible", "hidden", "auto", "clip", "scroll", ""}},
    {"z-index", {"auto", "1", "-1", "5", "2", "0"}},
    {"visibility", {"visible", "hidden", "visible", "", "collapse", ""}},
    {"display", {"", "none", "", "flex", "inline-block", ""}},
    {"font-size", {"9px", "13px", "17.5px", "30px", "", "21px"}},
    {"text-decoration", {"none", "underline", "underline wavy red", "line-through 3px", "", ""}},
    {"isolation", {"auto", "isolate", "auto", "isolate", "", ""}},
    {"position", {"", "relative", "absolute", "fixed", "sticky", ""}},
    {"animation",
     {"none", "pulse 1s infinite", "slide .7s infinite alternate", "hue 1s infinite",
      "spin 2s infinite", ""}},
    {"fill", {"red", "url(#pt)", "url(#lg)", "none", "#0808", ""}},
    {"background-image", {"VECTOR", "VECTOR,linear-gradient(red,blue)", "VECTOR", "none", "", ""}},
    {"border-image",
     {"VECTOR 5 / 6px / 3px round", "linear-gradient(red,#08f) 4", "none", "", "", ""}},
    {"mask", {"VECTOR", "VECTOR 3px 4px / 31px 17px", "none", "none", "", ""}},
    {"list-style", {"none", "inside square", "VECTOR", "", "", ""}},
    {"rotate", {"none", "45deg", "x 50deg", "y 30deg", "-10deg", ""}},
    {"translate", {"none", "9px", "-30px 12px", "0 0 40px", "50% 50%", ""}},
    {"transform-origin", {"0 0", "100% 50%", "7px 90px", "", "50% 50% 30px", ""}},
    {"transform-style", {"flat", "preserve-3d", "flat", "preserve-3d", "", ""}},
    {"perspective", {"none", "150px", "400px", "none", "", ""}},
    {"backface-visibility", {"visible", "hidden", "", "", "", ""}},
    {"offset-path", {"none", "path('M0 0L60 30')", "circle(30px)", "none", "", ""}},
    {"will-change", {"auto", "transform", "opacity", "", "", ""}},
    {"contain", {"none", "paint", "layout", "strict", "content", ""}},
    {"zoom", {"1", "1.3", ".7", "1", "", ""}},
    {"writing-mode", {"horizontal-tb", "vertical-rl", "vertical-lr", "", "", ""}},
    {"background-attachment", {"scroll", "fixed", "local", "", "", ""}},
    {"background-clip", {"border-box", "text", "content-box", "", "", ""}},
};

/**
 * Pick one of the elements a to x of the pages.
 * @return (char)
 */
static char any_id(void) { return (char)('a' + rnd(24)); }

/**
 * Do one random thing to the page and describe it.
 * @param say (Buf*)
 * @return (void)
 */
static void change(Buf* say) {
    Buf b        = {0};
    const int kd = rnd(24);
    if (kd < 12) {
        const int k = rnd(ARRAY_LEN(CHANGES));
        buf_printf(&b, "style('%c','%s',`%s`)", any_id(), CHANGES[k].prop, CHANGES[k].v[rnd(6)]);
    } else if (kd == 12)
        buf_printf(&b, "tree('%c',%d)", any_id(), rnd(6));
    else if (kd == 13)
        buf_printf(&b, "ink(%d,%d,%d)", rnd(90), rnd(70), rnd(360));
    else if (kd == 14)
        buf_printf(&b, "$('q').scrollTo(%d,%d)", rnd(60), rnd(200));
    else if (kd == 15)
        buf_printf(&b, "$('m').scrollTop=%d", rnd(60));
    else if (kd == 16)
        buf_printf(&b, "getSelection().selectAllChildren($('%c'))", any_id());
    if (b.n) {
        buf_puts(say, buf_str(&b));
        buf_printf(&b, ";0");
        buf_putc(&b, 0);
        js(b.p);
    } else if (kd < 20) {
        const f32 x = (f32)rnd(VIEW_W), y = (f32)rnd(VIEW_H);
        buf_printf(say, "mouse to %g %g", (f64)x, (f64)y);
        at(x, y);
        if (kd == 19) {
            press(0, 1);
            lift(0, 1);
            buf_puts(say, S(" click"));
        }
    } else if (kd == 20) {
        const f32 y = (f32)rnd(500) * (f32)rnd(2);
        buf_printf(say, "scroll to %g", (f64)y);
        page_scroll_to(P, 0, y, rnd(3) == 0);
    } else if (kd < 23) {
        page_edit_command(P, "selectAll");
        buf_puts(say, S("select all"));
    } else {
        const char c[] = {(char)('a' + rnd(26)), 0};
        page_insert_text(P, str_c(c), false);
        buf_puts(say, S("typing"));
    }
    buf_free(&b);
}

/**
 * Have the page laid out and its paint order found from scratch, with nothing else about it new.
 * @return (void)
 */
static void lay_out_again(void) {
    f32 w, h, dpr;
    page_viewport(P, &w, &h, &dpr);
    page_resize(P, (int)w, (int)h + 1, dpr);
    page_update_rendering(P);
    page_resize(P, (int)w, (int)h, dpr);
    page_update_rendering(P);
}

/**
 * Take a page through random changes, comparing after each what the ring shows with a whole paint.
 * @param name (const char*)
 * @param html (const char*)
 * @param dpr (f32)
 * @param steps (int)
 * @return (int) how many frames were painted in part
 */
static int run(const char* name, const char* html, f32 dpr, int steps) {
    Buf page = {0}, last = {0};
    buf_printf(&page, "%s%s%s", STYLE, html, SCRIPT);
    buf_putc(&page, 0);
    load(page.p);
    page_resize(P, VIEW_W, VIEW_H, dpr);
    if (g_keep)
        js("{ const v = document.querySelector('svg#a');"
           "if (v) v.style.width = v.style.height = '200px' }");
    page_run(P, 50);
    Ring r  = {0};
    Tally t = {0};
    ring_size(&r);
    int bad = 0;
    for (int i = 0; i < steps && bad < 3; i++) {
        buf_printf(&last, "\n  ");
        for (int k = rnd(3); k > 0; k--) {
            change(&last);
            buf_puts(&last, S("; "));
        }
        pass(rnd(20));
        if (!g_keep)
            paint_kept_trim(INFINITY);
        const Surface* s = show(&r, &t);
        paint_invalidate(page_layout(P), NULL);
        CanvasSum none = {0};
        paint_kept_trim(INFINITY);
        page_paint_over(P, r.full, &none);
        canvas_sum_free(&none);
        if (!same_pixels(s, r.full, name)) {
            const size_t from = last.n > 700 ? last.n - 700 : 0;
            fprintf(stderr, "step %d, dpr %g, after%.*s\n", i, (f64)dpr, (int)(last.n - from),
                    last.p + from);
            save(s, "ring");
            save(r.full, "full");
            CHECK(!"the ring shows what a whole paint does");
            ring_size(&r);
            bad++;
        } else if (!again(r.full)) {
            bad++;
            fprintf(stderr, "%s, step %d, dpr %g\n", name, i, (f64)dpr);
            CHECK(!"painting a part again changes nothing");
        }
    }
    printf("%s at %g: %d frames the same, %d in part, %d whole; %.0f%% of all pixels painted\n",
           name, (f64)dpr, t.same, t.part, t.whole, 100 * t.px / MAX(1, t.same + t.part + t.whole));
    ring_free(&r);
    buf_free(&page);
    buf_free(&last);
    return t.part;
}

/**
 * Check that what a changed transform, opacity or colour leaves of layout and paint order is what
 * a new layout would give.
 * @return (void)
 */
static void t_kept_layout(void) {
    Buf page = {0};
    buf_printf(&page, "%s%s%s", STYLE, BOXES, SCRIPT);
    buf_putc(&page, 0);
    load(page.p);
    page_resize(P, VIEW_W, VIEW_H, 1);
    page_run(P, 50);
    js("for (const a of document.getAnimations()) a.cancel()");
    Surface *was = surface_new(VIEW_W, VIEW_H), *now = surface_new(VIEW_W, VIEW_H);
    static const char* const props[] = {"transform",        "scale",     "opacity",  "color",
                                        "background-color", "translate", "overflow", "rotate"};
    for (int i = 0; i < 150 && !t_fail_; i++) {
        Buf b = {0};
        for (int k = 0; k < 2; k++) {
            const char* prop = props[rnd(ARRAY_LEN(props))];
            for (size_t j = 0; j < ARRAY_LEN(CHANGES); j++)
                if (!strcmp(CHANGES[j].prop, prop))
                    buf_printf(&b, "style('%c','%s',`%s`);", any_id(), prop, CHANGES[j].v[rnd(6)]);
        }
        buf_putc(&b, 0);
        js("document.querySelectorAll('div').forEach(e => e.style.transition = 'none')");
        js(b.p);
        page_update_rendering(P);
        page_paint(P, was);
        const char* sizes = "[...document.querySelectorAll('*')].map(e => [e.scrollWidth, "
                            "e.scrollHeight, e.scrollTop]).join(' ')";
        Str s             = js(sizes);
        Buf kept          = {0};
        buf_puts(&kept, s);
        lay_out_again();
        page_paint(P, now);
        CHECK_STR(buf_str(&kept), js(sizes));
        CHECK(same_pixels(was, now, b.p));
        buf_free(&kept);
        buf_free(&b);
    }
    surface_free(was);
    surface_free(now);
    buf_free(&page);
}

/**
 * Check that a small animation on a quiet page paints a small part of it, and an idle page nothing.
 * @return (void)
 */
static void t_small(void) {
    load(
        "<style>@keyframes a { to { transform: scale(2); opacity: .3 } } #a { width: 10px; height: "
        "10px; margin: 100px; background: #06c; animation: a 1s infinite alternate }</style>"
        "<div id=a></div><p id=b>Nothing happens down here.");
    Ring r  = {0};
    Tally t = {0};
    ring_size(&r);
    for (int i = 0; i < 500 && (t.whole < RING || t.part < RING); i++) {
        pass(5);
        show(&r, &t);
    }
    t = (Tally){0};
    for (int i = 0; i < 40; i++) {
        pass(17);
        show(&r, &t);
    }
    CHECK(t.whole == 0 && t.part > 4);
    CHECK(t.px / t.part < 0.02);
    js("$('a').remove()");
    for (int i = 0; i < 9; i++) {
        pass(17);
        page_mark_dirty(P);
        if (i == RING)
            t = (Tally){0};
        show(&r, &t);
    }
    CHECK(t.same == 9 - RING && !t.part && !t.whole);
    ring_free(&r);
}

/**
 * Test that a page that changes all over is mostly painted without looking for what changed, and
 * that this ends soon after the changes do.
 * @return (void)
 */
static void t_busy(void) {
    load("<style>div{position:fixed;inset:0}i{position:fixed;width:9px;height:9px}</style>"
         "<div id=a></div><i id=b></i>");
    page_resize(P, VIEW_W, VIEW_H, 1);
    page_run(P, 50);
    Ring r  = {0};
    Tally t = {0};
    ring_size(&r);
    int looks = 0;
    for (int i = 0; i < 200; i++) {
        js(i & 1 ? "$('a').style.background='red'" : "$('a').style.background='blue'");
        looks += page_sum(P, r.w, r.h) != NULL;
        page_paint_over(P, r.full, &r.shown[0]);
        CHECK((r.full->px[(VIEW_H - 1) * r.full->stride] & 0xFF0000) == (i & 1 ? 0xFF0000 : 0));
    }
    CHECK(looks > 4 && looks < 50);
    for (int i = 0; i < 60; i++) {
        js(i & 1 ? "$('b').style.background='red'" : "$('b').style.background='lime'");
        if (i == 50)
            t = (Tally){0};
        show(&r, &t);
    }
    CHECK(t.part == 9 || t.part == 10);
    ring_free(&r);
}

/**
 * Paint every tile of a page alone over a picture of it: nothing may change.
 * @param name (const char*)
 * @param html (const char*)
 * @param dpr (f32)
 * @return (void)
 */
static void each_tile(const char* name, const char* html, f32 dpr) {
    Buf page = {0};
    buf_printf(&page, "%s%s%s", STYLE, html, SCRIPT);
    buf_putc(&page, 0);
    load(page.p);
    page_resize(P, VIEW_W, VIEW_H, dpr);
    page_run(P, 50);
    js("for (const a of document.getAnimations()) a.pause()");
    page_update_rendering(P);
    const int w = (int)lroundf(VIEW_W * dpr), h = (int)lroundf(VIEW_H * dpr);
    Surface *whole = surface_new(w, h), *s = surface_new(w, h);
    CanvasSum was = {0};
    CHECK(page_sum(P, w, h) || page_sum(P, w, h));
    page_paint_over(P, whole, &was);
    memcpy(s->px, whole->px, (size_t)s->stride * (size_t)h * 4);
    const int n = was.nx * was.ny;
    CHECK(n >= VIEW_W * VIEW_H / 32 / 32);
    for (int i = 0; i < n; i++) {
        was.tiles[i]++;
        page_paint_over(P, s, &was);
    }
    if (!same_pixels(s, whole, name)) {
        CHECK(!"painting tile by tile gives the same");
        save(s, "tiles");
        save(whole, "whole");
    }
    canvas_sum_free(&was);
    surface_free(whole);
    surface_free(s);
    buf_free(&page);
}

/**
 * Scroll a page by a little at a time: most of each frame is the one before, moved, and it is what
 * a whole painting gives.
 * @param name (const char*)
 * @param html (const char*)
 * @param dpr (f32)
 * @return (void)
 */
static void scrolled(const char* name, const char* html, f32 dpr) {
    Buf page = {0};
    buf_printf(&page, "%s%s%s<div style='height:4000px'></div>", STYLE, html, SCRIPT);
    buf_putc(&page, 0);
    load(page.p);
    page_resize(P, VIEW_W, VIEW_H, dpr);
    page_run(P, 50);
    js("for (const a of document.getAnimations()) a.pause()");
    page_update_rendering(P);
    Ring r  = {0};
    Tally t = {0};
    ring_size(&r);
    show(&r, &t);
    f32 y = 0;
    for (int i = 0; i < 60; i++) {
        y += i < 40 ? (f32)rnd(90) / 7 : -(f32)rnd(120) / 7;
        page_scroll_to(P, 0, y, false);
        page_update_rendering(P);
        const Surface* s = show(&r, &t);
        CanvasSum none   = {0};
        paint_kept_trim(INFINITY);
        page_paint_over(P, r.full, &none);
        canvas_sum_free(&none);
        if (!same_pixels(s, r.full, name)) {
            fprintf(stderr, "scrolled to %g in step %d, dpr %g\n", (f64)y, i, (f64)dpr);
            save(s, "ring");
            save(r.full, "full");
            CHECK(!"a page that is moved is as if painted there");
            break;
        }
    }
    CHECK(t.moved > 30);
    ring_free(&r);
    buf_free(&page);
}

static const char BARS[] =
    "<div style='position:sticky;top:0;height:30px;background:#fff8;backdrop-filter:blur(6px);"
    "z-index:3'>glass</div><div style='position:fixed;right:9px;bottom:9px;width:50px;height:20px;"
    "background:#c30;box-shadow:0 2px 6px #0008'>fixed</div><div id=p style='width:33.3%;margin:"
    "7.3px auto;transform:translate(.4px,.7px)'>A few words <i>between</i> the pixels of the screen"
    "</div><div style='filter:blur(5px);background:#0a5;height:90px;margin:20px'></div><div style="
    "'transform:rotate(3deg);background:#fd0;width:150px'>turned a little</div><p>Text that goes "
    "on "
    "for some lines, so that there is something to see on the page while it is scrolled along.</p>"
    "<div style='height:600px;margin:9px;background:repeating-linear-gradient(20deg,#fff 0 "
    "9px,#def "
    "9px 20px);border-radius:20px'></div>";

static const char BLOBS[] =
    "<div style='position:absolute;left:-60px;top:20px;width:200px;height:200px;border-radius:50%;"
    "background:#36c;filter:blur(40px);opacity:.6'></div><div style='position:absolute;left:150px;"
    "top:260px;width:180px;height:170px;background:linear-gradient(20deg,#c36,#fc3);"
    "filter:blur(23px) saturate(1.5)'>in it</div><div style='position:absolute;left:33.3px;"
    "top:480.4px;width:90px;height:90px;background:#383;filter:drop-shadow(4px 9px 18px #000c);"
    "border-radius:9px'></div><div style='position:absolute;left:20px;top:380px;width:170px;"
    "height:90px;background:#fff4;backdrop-filter:blur(18px)'>glass</div>"
    "<p style='position:relative'>Text over what is blurred, for some lines and then some more of "
    "them, until it is long enough.</p>";

static const f32 dprs[] = {1, 2, 1.5f};

/**
 * A strip that only the stroke around some text reaches is painted like the same strip of a whole
 * page.
 * @return (void)
 */
static void t_thick_stroke(void) {
    load("<style>body{margin:0;background:#fff}</style><div style='margin:150px;font-size:12px;"
         "-webkit-text-stroke:60px #06c;text-shadow:90px 60px red'>WW</div>");
    page_resize(P, VIEW_W, VIEW_H, 1);
    page_run(P, 50);
    Surface* whole = surface_new(VIEW_W, VIEW_H);
    Surface* strip = surface_new(VIEW_W, 10);
    page_paint(P, whole);
    for (int y = 100; y < 300; y += 10) {
        page_paint_part(P, (Rect){0, (f32)y, VIEW_W, 10}, 1, strip);
        const Surface crop = {.px     = whole->px + (size_t)y * (size_t)whole->stride,
                              .w      = VIEW_W,
                              .h      = 10,
                              .stride = whole->stride};
        CHECK(same_pixels(strip, &crop, "stroke"));
    }
    surface_free(whole);
    surface_free(strip);
}

/**
 * Paint documents of the disk tile by tile.
 * @param names (char**)
 * @param n (int)
 * @return (void)
 */
static void files(char** names, int n) {
    for (int i = 0; i < n; i++) {
        Buf b = {0};
        CHECK(file_read(names[i], &b));
        buf_putc(&b, 0);
        each_tile(names[i], b.p, dprs[i % 3]);
        buf_free(&b);
    }
}

/**
 * Test painting in parts against painting whole.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    const char *seed = getenv("SEED"), *steps = getenv("STEPS");
    g_seed      = seed ? (u32)atoi(seed) : 1;
    const int n = steps ? atoi(steps) : 160;
    setup();
    if (argc > 1) {
        files(argv + 1, argc - 1);
        teardown();
        TEST_DONE();
    }
    t_small();
    t_busy();
    t_thick_stroke();
    t_kept_layout();
    for (size_t i = 0; i < ARRAY_LEN(dprs); i++) {
        scrolled("bars", BARS, dprs[i]);
        scrolled("blobs", BLOBS, dprs[i]);
        scrolled("boxes", BOXES, dprs[i]);
        scrolled("images", IMAGES, dprs[i]);
        scrolled("far", FAR, dprs[i]);
    }
    int part = 0;
    for (size_t i = 0; i < ARRAY_LEN(dprs); i++) {
        part += run("boxes", BOXES, dprs[i], n);
        part += run("images", IMAGES, dprs[i], n);
        part += run("far", FAR, dprs[i], n);
    }
    CHECK(part > n);
    g_keep = true;
    g_near = 3;
    for (size_t i = 0; i < ARRAY_LEN(dprs); i++) {
        run("boxes", BOXES, dprs[i], n);
        run("far", FAR, dprs[i], n);
    }
    g_near = 1;
    g_keep = false;
    for (size_t i = 0; i < ARRAY_LEN(OUT); i++)
        each_tile(OUT[i], OUT[i], dprs[i % 3]);
    teardown();
    TEST_DONE();
}
