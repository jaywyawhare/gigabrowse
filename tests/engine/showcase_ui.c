#include "input_page.h"

#define WORKER(src)                                                                                \
    "const W = f => new Worker(URL.createObjectURL(new Blob(['(' + f + ')()'])));"                 \
    "const w = W(() => {" src "}); w.onerror = e => log('error', e.message);"                      \
    "w.onmessage = e => log(e.data);"

/**
 * Run the page until its log has n entries, for three seconds at most.
 * @param n (int)
 * @return (void)
 */
static void until(int n) {
    const f64 end = now_ms() + 3000;
    while (now_ms() < end && atoi(js("L.length").p) < n) {
        page_run(P, 20);
        page_update_rendering(P);
    }
}

/**
 * Return the pixel at the middle of an element as it is painted, 0xRRGGBB.
 * @param id (const char*)
 * @return (u32)
 */
static u32 pixel(const char* id) {
    const Rect r = rect(id);
    Surface* s   = surface_new(800, 600);
    page_paint(P, s);
    const u32 px = s->px[(int)(r.y + r.h / 2) * s->stride + (int)(r.x + r.w / 2)];
    surface_free(s);
    return px & 0xFFFFFF;
}

/**
 * A canvas drawn by a worker: what it shows, its size, and what the page may do with it.
 * @return (void)
 */
static void t_worker_canvas(void) {
    load("<canvas id=c width=100 height=50></canvas>");
    js(WORKER("let c, g; onmessage = e => { if (e.data.c) { c = e.data.c; g = c.getContext('2d');"
              "  postMessage(c.width + 'x' + c.height + ' ' + (c instanceof OffscreenCanvas)); }"
              "  else if (e.data.w) c.width = e.data.w;"
              "  g.fillStyle = e.data.f; g.fillRect(0, 0, 500, 500);"
              "  let n = 0; requestAnimationFrame(function f() { if (++n < 5)"
              "    return requestAnimationFrame(f); postMessage('drawn'); }) }"));
    js("const o = $('c').transferControlToOffscreen(); w.postMessage({c: o, f: '#0a0'}, [o]);"
       "log(o.width, o.height)");
    until(3);
    LOGGED("0 0 100x50 true drawn");
    CHECK(pixel("c") == 0x00AA00);
    js("const g = document.createElement('canvas').getContext('2d'); g.drawImage($('c'), 0, 0);"
       "log(g.getImageData(5, 5, 1, 1).data.join());"
       "try { $('c').getContext('2d') } catch (e) { log(e.name) }"
       "try { $('c').width = 5 } catch (e) { log(e.name) }"
       "w.postMessage({w: 200, f: '#00f'})");
    until(4);
    LOGGED("0,170,0,255 InvalidStateError InvalidStateError drawn");
    CHECK(pixel("c") == 0x0000FF);
    js("log($('c').width, $('c').offsetWidth)");
    LOGGED("200 200");
    js("$('c').remove(); w.postMessage({f: 'red'})");
    until(1);
    LOGGED("drawn");
}

/**
 * Bitmaps go to a worker and back, moved and copied; what cannot move says so.
 * @return (void)
 */
static void t_bitmaps(void) {
    load("<canvas id=c width=20 height=10></canvas>");
    js(WORKER("onmessage = e => { const b = e.data, c = new OffscreenCanvas(b.width, b.height),"
              " g = c.getContext('2d'); g.drawImage(b, 0, 0); g.fillStyle = '#00f';"
              " g.fillRect(0, 0, 5, 10); const m = c.transferToImageBitmap(); postMessage(m, [m]);"
              " try { postMessage(c, [c]) } catch (x) { postMessage(x.name) } }"));
    js("w.onmessage = e => { if (typeof e.data == 'string') return log(e.data);"
       "  $('c').getContext('bitmaprenderer').transferFromImageBitmap(e.data);"
       "  log(e.data.width) };"
       "const s = new OffscreenCanvas(20, 10), g = s.getContext('2d'); g.fillStyle = '#c00';"
       "g.fillRect(0, 0, 20, 10); const b = s.transferToImageBitmap(); w.postMessage(b);"
       "log(b.width); w.postMessage(b, [b]); log(b.width);"
       "try { w.postMessage(b) } catch (e) { log(e.name) }"
       "try { w.postMessage(1, [new OffscreenCanvas(1, 1), s]) } catch (e) { log(e.name) }");
    until(8);
    LOGGED("20 0 DataCloneError InvalidStateError 0 InvalidStateError 0 InvalidStateError");
    CHECK(pixel("c") == 0xCC0000);
    js("w.terminate(); w.postMessage(new OffscreenCanvas(5, 5))");
}

/**
 * Pages that go while their worker draws, and workers that end while the page shows them.
 * @return (void)
 */
static void t_worker_gone(void) {
    for (int i = 0; i < 6; i++) {
        load("<canvas id=c width=300 height=300></canvas>");
        js(WORKER("onmessage = e => { const g = e.data.getContext('2d'); let n = 0;"
                  "  setInterval(() => { g.fillStyle = 'rgb(0,' + (n++ & 255) + ',0)';"
                  "  g.fillRect(0, 0, 300, 300) }, 0); postMessage('on') }"));
        js("const o = $('c').transferControlToOffscreen(); w.postMessage(o, [o]);");
        until(1);
        LOGGED("on");
        if (i & 1)
            js("w.terminate()");
        page_run(P, 30);
    }
}

/**
 * Pictures that go to another thread, or are drawn on there, while a large canvas has still to
 * paint them.
 * @return (void)
 */
static void t_put_off(void) {
    load("<canvas id=c width=900 height=700></canvas>");
    js(WORKER("let g; onmessage = e => { const d = e.data; if (d instanceof ImageBitmap) {"
              "  d.close(); return postMessage('closed') } g = d.getContext('2d'); let n = 0;"
              "  setInterval(() => { g.fillStyle = n++ & 1 ? '#0a0' : '#0b0';"
              "  g.fillRect(0, 0, 900, 700) }, 0); postMessage('on') }"));
    js("const o = $('c').transferControlToOffscreen(); w.postMessage(o, [o]);"
       "const big = document.createElement('canvas'); big.width = 900; big.height = 700;"
       "const g = big.getContext('2d'), s = new OffscreenCanvas(300, 300), k = s.getContext('2d'),"
       "  q = document.createElement('canvas').getContext('2d'),"
       "  at = (x, y) => x.getImageData(0, y, 1, 1).data.join(); let was");
    until(1);
    LOGGED("on");
    page_run(P, 50);
    int odd = 0;
    for (int i = 0; i < 40; i++) {
        js("{ k.fillStyle = '#c00'; k.fillRect(0, 0, 300, 300); g.reset();"
           "const b = s.transferToImageBitmap(); q.drawImage($('c'), 0, 0); was = at(q, 0);"
           "for (let i = 0; i < 20; i++) g.drawImage($('c'), 0, 0);"
           "g.drawImage(b, 0, 0); w.postMessage(b, [b]) }");
        page_run(P, 40);
        odd += !str_eq(js("at(g, 0) == '204,0,0,255' && at(g, 400) == was && at(g, 699) == was"),
                       S("true"));
        odd += !(pixel("c") == 0x00AA00 || pixel("c") == 0x00BB00);
    }
    CHECK(!odd);
    js("w.terminate()");
}

/**
 * Move the mouse by a distance, as a host does whose pointer stands still.
 * @param dx (f32)
 * @param dy (f32)
 * @return (void)
 */
static void push(f32 dx, f32 dy) {
    M.dx = dx;
    M.dy = dy;
    at(M.x + dx, M.y + dy);
    M.dx = M.dy = 0;
}

/**
 * Pointer lock: who may have it, what events say, and every way it ends.
 * @return (void)
 */
static void t_pointer_lock(void) {
    load("<div id=a style='width:200px;height:100px'></div><div id=b "
         "style='width:200px;height:100px'></div>");
    js("on(document, 'pointerlockchange pointerlockerror', e => log(e.type, "
       "document.pointerLockElement ? document.pointerLockElement.id : '-'));"
       "$('a').requestPointerLock().catch(e => log(e.name))");
    settle();
    LOGGED("NotAllowedError pointerlockerror -");
    js("$('a').onclick = () => $('a').requestPointerLock().then(() => log('locked'))");
    click("a");
    settle();
    LOGGED("locked pointerlockchange a");
    CHECK(H.locked && H.locks == 1);
    js("window.told = 1; on(window, 'mousemove', e => told && log(e.target.id, e.movementX, "
       "e.movementY, e.clientX,"
       " e.clientY)); on(window, 'mousedown', e => log('down', e.target.id));"
       "on(window, 'wheel', e => log('wheel', e.target.id));");
    push(500, -7);
    push(-3, 300);
    LOGGED("a 500 -7 100 50 a -3 300 100 50");
    M.x = 100, M.y = 150;
    press(0, 1);
    lift(0, 1);
    wheel(0, 5);
    LOGGED("down a locked wheel a");
    press(2, 1);
    lift(2, 1);
    CHECK(!H.menus);
    settle();
    js("L.length = 0; document.exitPointerLock()");
    settle();
    LOGGED("pointerlockchange -");
    CHECK(!H.locked);
    js("$('b').requestPointerLock()");
    settle();
    LOGGED("pointerlockchange b");
    CHECK(page_take_pointer(P) && !page_take_pointer(P));
    settle();
    LOGGED("pointerlockchange -");
    js("$('b').requestPointerLock().catch(e => log(e.name))");
    settle();
    LOGGED("NotAllowedError pointerlockerror -");
    js("told = 0");
    click("a");
    settle();
    js("L.length = 0; $('a').remove()");
    settle();
    LOGGED("pointerlockchange -");
    CHECK(!H.locked);
    js("$('b').onclick = e => e.target.requestPointerLock({unadjustedMovement: e.shiftKey})"
       ".catch(e => log(e.name))");
    M.shift = true;
    click("b");
    M.shift = false;
    settle();
    LOGGED("down b NotSupportedError pointerlockerror -");
    click("b");
    settle();
    LOGGED("down b pointerlockchange b");
    page_focus(P, false);
    settle();
    LOGGED("pointerlockchange -");
    CHECK(!H.locked);
    page_focus(P, true);
    H.locks = -1;
    click("b");
    settle();
    LOGGED("down b NotSupportedError pointerlockerror -");
    H.locks = 0;
    click("b");
    CHECK(H.locked);
    js("document.exitPointerLock()");
    load("<div id=a>x</div>");
    js("$('a').requestPointerLock().catch(e => log(e.name))");
    settle();
    LOGGED("NotAllowedError");
    CHECK(!H.locked);
    js("$('a').onclick = () => $('a').requestPointerLock()");
    click("a");
    CHECK(H.locked);
    load("<iframe id=f sandbox='allow-scripts' width=300 height=100 srcdoc=\"<body style='height:"
         "100px' onclick='document.body.requestPointerLock().catch(e => document.title = "
         "e.name)'>\"></iframe>");
    CHECK(!H.locked);
    settle();
    click("f");
    settle();
    CHECK(!H.locked && !H.locks);
}

/**
 * What a movement says of itself: the distance, and the list that drawing pages use.
 * @return (void)
 */
static void t_movement(void) {
    load_at("<div id=a style='width:200px;height:100px'></div>", S("https://example.test/"));
    js("on($('a'), 'pointermove', e => { const [c] = e.getCoalescedEvents(); log(e.movementX, "
       "e.getCoalescedEvents().length, c.clientX == e.clientX, c.movementX, c.type, c.isTrusted, "
       "c.pressure, e.getPredictedEvents().length) }); on($('a'), 'pointerdown', e => "
       "log(e.movementX, e.pressure, e.getCoalescedEvents().length))");
    at(10, 10);
    js("L.length = 0");
    push(5, 0);
    LOGGED("5 1 true 5 pointermove true 0 0");
    press(0, 1);
    push(-2, 1);
    lift(0, 1);
    LOGGED("0 0.5 0 -2 1 true -2 pointermove true 0.5 0");
}

/**
 * Transforms in percent, as tween libraries and sliders set them frame by frame.
 * @return (void)
 */
static void t_percent(void) {
    load("<div id=a style='width:200px;height:100px'></div>");
    js("const y = t => { $('a').style.transform = t; const r = $('a').getBoundingClientRect();"
       "log(r.x, r.y) }; y('translate(0%, 100%)'); y('translate(0%, 80%) translate3d(0px, 0px, "
       "0px)');"
       "y('translate(0%, 20%) translate3d(0px, 0px, 0px)'); y('translate(0px, 0px)');"
       "y('translateX(-100%)'); y('translateX(calc(50% + 1px))'); y('translateX(calc(25% + "
       "1px))')");
    LOGGED("0 100 0 80 0 20 0 0 -200 0 101 0 51 0");
    js("$('a').style.transform = 'translateX(-100%)'; $('a').offsetTop;"
       "$('a').style.transition = 'transform 1s'; $('a').offsetTop;"
       "$('a').style.transform = 'translateX(0)'; log($('a').getAnimations().length)");
    LOGGED("1");
    js("const half = (x, y) => { const e = $('a'); e.style.transition = 'none';"
       "e.style.transform = x; e.offsetTop; e.style.transition = 'transform 1s linear';"
       "e.style.transform = y; const g = e.getAnimations(); if (!g[0]) return log('none');"
       "g[0].pause(); g[0].currentTime = 500; log(getComputedStyle(e).transform); g[0].cancel() };"
       "half('translate(-50%, 0px)', 'scale(2)'); half('matrix(1, 0, 0, 1, 5, 5)', "
       "'scale(3) translateY(10%)'); half('rotate(90deg) translateX(10%)', 'scale(2)')");
    LOGGED("matrix(1.5, 0, 0, 1.5, -50, 0) matrix(2, 0, 0, 2, 2.5, 17.5) none");
}

/**
 * Animations that go with scrolling instead of the time: of the document, of a box, of an element
 * on its way through, and by name.
 * @return (void)
 */
static void t_timelines(void) {
    load("<style>@keyframes w { from { width: 0px } to { width: 100px } } .t { height: 5px;"
         "position: fixed; animation: w linear both } #a { animation-timeline: scroll() }"
         "#b { animation-timeline: scroll(root); animation-range: 100px 300px }"
         "#e { animation: w 1s linear; animation-timeline: --box } #box { height: 100px; width:"
         "200px; overflow: auto; scroll-timeline: --box } #in { height: 500px }"
         "#s { height: 200px; margin-top: 1000px; animation: w linear both; animation-timeline:"
         "view() } #n { animation-timeline: --sub; animation-range: entry }"
         "body { height: 3000px; timeline-scope: --sub } #s { view-timeline-name: --sub }"
         "</style><div class=t id=a></div><div class=t id=b></div><div class=t id=n></div>"
         "<div id=box><div id=in><div id=e>x</div></div></div><div id=s></div>");
    js("const W = i => +parseFloat(getComputedStyle($(i)).width).toFixed(1);"
       "var all = () => log(W('a'), W('b'), W('n'), W('e'), W('s'))");
    settle();
    js("all()");
    LOGGED("0 0 0 0 0");
    js("scrollTo(0, 240); $('box').scrollTop = 100");
    settle();
    js("all()");
    LOGGED("10 70 0 25 0");
    js("scrollTo(0, 600)");
    settle();
    js("all()");
    LOGGED("25 100 50 25 12.5");
    js("scrollTo(0, 1200); $('box').scrollTop = 200");
    settle();
    js("all()");
    LOGGED("50 100 100 50 87.5");
    js("scrollTo(0, 0)");
    settle();
    js("all(); log(CSS.supports('animation-timeline: scroll()'), CSS.supports('animation-timeline',"
       "'spin')); $('a').style.animation = 'w 1s'; "
       "log(getComputedStyle($('a')).animationTimeline)");
    LOGGED("0 0 0 50 0 true false auto");
    js("log($('a').getAnimations().length, $('a').getAnimations()[0].playState)");
    LOGGED("1 running");
}

/**
 * Press buttons of a game controller and let the page look.
 * @param i (int)
 * @param pressed (u32) bits
 * @param x (f32) of the left stick
 * @return (void)
 */
static void pad(int i, u32 pressed, f32 x) {
    H.pads |= 1u << i;
    H.pad[i] = (PadState){.pressed = pressed, .axis = {x}, .rumbles = i == 0};
    for (int k = 0; k < PAD_BUTTONS; k++)
        H.pad[i].button[k] = pressed >> k & 1 ? 1 : 0;
    page_pads_look(P);
    settle();
}

/**
 * Game controllers: nothing before a button is pressed, then live values, and nothing for pages
 * without the keyboard.
 * @return (void)
 */
static void t_gamepad(void) {
    const char* all = "navigator.getGamepads().map(g => g && g.index).join()";
    load("");
    JS(all, ",,,");
    js("on(window, 'gamepadconnected gamepaddisconnected', e => log(e.type, e.gamepad.index, "
       "e.gamepad.connected))");
    pad(1, 0, 0.7f);
    JS(all, ",,,");
    LOGGED("");
    pad(1, 1u << 3, 0.5f);
    LOGGED("gamepadconnected 1 true");
    JS(all, ",1,,");
    js("var g = navigator.getGamepads()[1]; log(g.mapping, g.axes.join(), g.buttons.length, "
       "g.buttons[3].pressed, g.buttons[3].value, g.buttons[2].pressed, g.timestamp > 0, "
       "Object.isFrozen(g.axes), g === navigator.getGamepads()[1]); var was = g.buttons");
    LOGGED("standard 0.5,0,0,0 17 true 1 false true true true");
    js("log(was === g.buttons)");
    pad(1, 1u << 16, -1);
    js("log(was === g.buttons, g.buttons[16].touched, g.axes[0])");
    LOGGED("true false true -1");
    pad(0, 0, 0);
    JS(all, ",1,,");
    pad(0, 1, 0);
    LOGGED("gamepadconnected 0 true");
    page_focus(P, false);
    H.pad[1].pressed = 1;
    page_run(P, 50);
    JS("g.buttons[0].pressed", "false");
    page_focus(P, true);
    settle();
    JS("g.buttons[0].pressed", "true");
    LOGGED("");
    H.pads = 1;
    settle();
    LOGGED("gamepaddisconnected 1 false");
    JS(all, "0,,,");
    js("var a = navigator.getGamepads()[0].vibrationActuator;"
       "log(a === navigator.getGamepads()[0].vibrationActuator, a.effects.join());"
       "a.playEffect('dual-rumble', {duration: 40, strongMagnitude: .5, weakMagnitude: 1})"
       ".then(r => log(r))");
    settle();
    LOGGED("true dual-rumble complete");
    CHECK(H.rumbles == 1 && H.strong == .5f && H.weak == 1 && H.rumble_ms == 40);
    js("a.playEffect('dual-rumble', {duration: 4000, weakMagnitude: 1}).then(r => log(r));"
       "setTimeout(() => a.reset().then(r => log(r)), 20)");
    settle();
    LOGGED("preempted complete");
    CHECK(H.rumbles == 3 && H.weak == 0 && H.rumble_ms == 0);
    js("for (const p of [{duration: 6000}, {strongMagnitude: 2}])"
       " a.playEffect('dual-rumble', p).catch(e => log(e.name));"
       "a.playEffect('trigger-rumble').catch(e => log(e.name))");
    settle();
    LOGGED("TypeError TypeError NotSupportedError");
    load("<iframe id=f src='data:text/html,x'></iframe>");
    pad(0, 1, 0);
    JS("try { frames[0].navigator.getGamepads() } catch (e) { e.name }", "SecurityError");
}

/**
 * A large bitmap is painted later and on several threads, one that script reads often at once: both
 * have the same pixels after any drawing.
 * @return (void)
 */
static void t_deferred(void) {
    load("");
    js("var seed = 5; const R = n => (seed = seed * 16807 % 2147483647) % n;"
       "const mk = f => { const c = document.createElement('canvas'); c.width = 900;"
       " c.height = 700; return c.getContext('2d', {willReadFrequently: f}) };"
       "var A = mk(false), B = mk(true), S = document.createElement('canvas');"
       "S.width = S.height = 40; var s = S.getContext('2d');"
       "const col = () => `rgb(${R(256)} ${R(256)} ${R(256)} / ${R(10) / 9})`;"
       "const modes = ['source-over', 'multiply', 'lighter', 'source-in', 'copy', 'xor',"
       " 'screen', 'destination-over'];"
       "const both = f => { f(A); f(B) };"
       "const steps = [() => { const c = col(), r = [R(900), R(700), R(400), R(300)];"
       "   both(g => { g.fillStyle = c; g.fillRect(...r) }) },"
       " () => { const c = col(), x = R(900), y = R(700), r = R(200); both(g => {"
       "   g.fillStyle = c; g.beginPath(); g.arc(x, y, r, 0, 5); g.fill() }) },"
       " () => { const c = col(), d = col(), x = R(900), y = R(700); both(g => {"
       "   const q = g.createRadialGradient(x, y, 0, x, y, 300); q.addColorStop(0, c);"
       "   q.addColorStop(1, d); g.fillStyle = q; g.fillRect(x - 300, y - 300, 600, 600) }) },"
       " () => { s.fillStyle = col(); s.fillRect(R(30), R(30), 20, 20); const x = R(900),"
       "   y = R(700); both(g => g.drawImage(S, x, y, 90, 70)) },"
       " () => both(g => g.save()), () => both(g => g.restore()),"
       " () => { const a = R(100) / 100 - .5, x = R(200); both(g => { g.rotate(a);"
       "   g.translate(x, 0) }) },"
       " () => { const x = R(500), y = R(400), r = R(200) + 90; both(g => { g.beginPath();"
       "   if (r & 1) g.arc(x, y, r, 0, 6.3); else g.rect(x, y, r, r); g.clip() }) },"
       " () => { const m = modes[R(8)]; both(g => g.globalCompositeOperation = m) },"
       " () => { const b = R(3) * 6, c = col(); both(g => { g.shadowBlur = b;"
       "   g.shadowOffsetX = b; g.shadowColor = c }) },"
       " () => { const f = ['none', 'blur(5px)', 'invert(1)'][R(3)]; both(g => g.filter = f) },"
       " () => { const c = col(), x = R(800), y = R(600); both(g => { g.strokeStyle = c;"
       "   g.lineWidth = 9; g.strokeRect(x, y, 200, 100); g.font = '40px Helvetica';"
       "   g.fillText('Text', x, y) }) },"
       " () => { const x = R(900), y = R(700); both(g => g.clearRect(x, y, 200, 90)) },"
       " () => { const x = R(300); both(g => g.drawImage(g.canvas, x, 9, 300, 300, 0, 0, 200, 90))"
       "   },"
       " () => { const i = s.getImageData(0, 0, 40, 40), x = R(800); both(g =>"
       "   g.putImageData(i, x, 50)) }];"
       "var same = () => { const a = new Uint32Array(A.getImageData(0, 0, 900, 700).data.buffer),"
       "  b = new Uint32Array(B.getImageData(0, 0, 900, 700).data.buffer); let n = 0;"
       "  for (let i = 0; i < a.length; i++) n += a[i] != b[i]; return n };"
       "var go = n => { for (let i = 0; i < n; i++) steps[R(steps.length)]() }");
    for (int i = 0; i < 12; i++) {
        js(i % 3 == 2 ? "both(g => g.reset())" : "");
        js("go(150)");
        JS("same()", "0");
    }
    js("both(g => g.reset()); A.fillStyle = '#0a0'; A.fillRect(0, 0, 900, 700);"
       "document.body.append(A.canvas); A.canvas.id = 'c'");
    CHECK(pixel("c") == 0x00AA00);
    js("A.fillStyle = '#00a'; A.fillRect(0, 0, 900, 700); A.canvas.width = 901;"
       "A.fillStyle = '#a00'; A.fillRect(0, 0, 900, 700)");
    CHECK(pixel("c") == 0xAA0000);
}

/**
 * Run the tests.
 * @return (int)
 */
int main(void) {
    setup();
    t_worker_canvas();
    t_bitmaps();
    t_worker_gone();
    t_put_off();
    t_pointer_lock();
    t_movement();
    t_deferred();
    t_gamepad();
    t_percent();
    t_timelines();
    teardown();
    TEST_DONE();
}
