#include "web_test.h"

/**
 * Set a style to the value it has: no mutation, since pages answer one by setting it again.
 * @return (void)
 */
static void same_style(void) {
    wt_run(
        "same style",
        "<body style='color: red'><script>const o = new MutationObserver(() => {}), s = "
        "document.body.style; s.display = 'block'; o.observe(document.body, {attributes: true}); "
        "s.display = 'block'; s.setProperty('display', 'BLOCK'); eq(o.takeRecords().length, 0, "
        "'the same'); s.display = 'flex'; eq(o.takeRecords().length, 1, 'another'); "
        "const long = 'x'.repeat(9000); s.setProperty('--v', long); o.takeRecords(); for (let i = "
        "0; i < 40; i++) s.setProperty('--v', long); eq(o.takeRecords().length, 0, 'long and the "
        "same'); eq(s.getPropertyValue('--v').length, 9000, 'still there'); "
        "done();</script>");
}

/**
 * Check clicks on a label's filler, an input's change of type and a readonly picker.
 * @return (void)
 */
static void forms(void) {
    wt_run("labels and types",
           "<body><label><input type=checkbox id=c><span tabindex=0 id=s>x</span></label><script>"
           "s.click(); eq(c.checked, true, 'focusable filler toggles'); const i = "
           "document.createElement('input'); i.value = 'foo'; i.type = 'file'; i.type = 'text'; "
           "eq(i.value, '', 'text, file, text'); done();</script>");
    wt_run("readonly picker",
           "<body><input type=color readonly id=c><script>try { c.showPicker(); } catch (e) { "
           "eq(e.name, 'NotAllowedError', 'only the missing gesture'); } done();</script>");
}

/**
 * Test the DOM from script where ranges, observers, shadow trees and elements meet.
 * @return (int)
 */
int main(void) {
    wt_run(
        "ranges and iterators",
        "<body><p id=a>one<b>two</b>three</p><script>\n"
        "const r = document.createRange(); r.setStart(a.firstChild, 1); r.setEnd(a.lastChild, 2);\n"
        "eq(r.toString(), 'netwoth', 'toString'); a.firstChild.splitText(2); eq(r.toString(), "
        "'netwoth', 'split keeps the range');\n"
        "a.normalize(); eq(r.startContainer, a.firstChild, 'normalize moves the boundary'); "
        "eq(r.startOffset, 1, 'and its offset');\n"
        "const f = r.cloneContents(); eq(f.childNodes.length, 3, 'clone'); eq(a.innerHTML, "
        "'one<b>two</b>three', 'clone leaves the tree');\n"
        "r.surroundContents(document.createElement('i')); eq(a.innerHTML, "
        "'o<i>ne<b>two</b>th</i>ree', 'surround');\n"
        "const it = document.createNodeIterator(a, NodeFilter.SHOW_TEXT); eq(it.nextNode().data, "
        "'o', 'iterator'); it.nextNode(); a.querySelector('i').remove(); eq(it.nextNode().data, "
        "'ree', 'the iterator survives a removal');\n"
        "const w = document.createTreeWalker(document.body, 1, n => n.localName === 'script' ? 1 : "
        "3); eq(w.nextNode().localName, 'script', 'walker');\n"
        "getSelection().selectAllChildren(a); eq(String(getSelection()), 'oree', 'selection'); "
        "document.addEventListener('selectionchange', () => done()); getSelection().collapse(a, "
        "0);</script>");
    same_style();
    forms();
    wt_run("observers", "<body><ul id=u></ul><script>\n"
                        "const seen = []; const o = new MutationObserver((l, me) => { for (const m "
                        "of l) seen.push(m.type + ':' + (m.attributeName || m.addedNodes.length + "
                        "'-' + m.removedNodes.length) + ':' + m.oldValue); });\n"
                        "o.observe(u, {childList: true, subtree: true, attributes: true, "
                        "attributeOldValue: true, characterDataOldValue: true});\n"
                        "u.innerHTML = '<li>1<li>2'; u.setAttribute('x', '1'); u.setAttribute('x', "
                        "'2'); u.firstChild.firstChild.data = 'z'; u.append('a', 'b');\n"
                        "queueMicrotask(() => { eq(seen.join(' '), 'childList:2-0:null "
                        "attributes:x:null attributes:x:1 characterData:0-0:1 childList:2-0:null', "
                        "'records in order'); o.disconnect(); u.remove(); "
                        "eq(o.takeRecords().length, 0, 'disconnected'); done(); });</script>");
    wt_run(
        "shadow",
        "<body><div id=h><span slot=s>x</span>y</div><script>\n"
        "const s = h.attachShadow({mode: 'open', serializable: true}); s.innerHTML = '<slot "
        "name=s></slot><p><slot>f</slot></p>';\n"
        "const [named, plain] = s.querySelectorAll('slot'); eq(named.assignedNodes()[0], "
        "h.firstChild, 'named slot'); eq(plain.assignedNodes()[0].data, 'y', 'default slot');\n"
        "let path; h.addEventListener('q', e => { path = e.composedPath().length; eq(e.target, h, "
        "'retargeted'); });\n"
        "s.querySelector('p').dispatchEvent(new Event('q', {bubbles: true, composed: true})); "
        "eq(path, 7, 'composed path');\n"
        "const own = new EventTarget(); own.addEventListener('z', e => { path = e.composedPath(); "
        "}); own.dispatchEvent(new Event('z')); eq(path.length === 1 && path[0], own, 'that of no "
        "node');\n"
        "let out = 0; h.addEventListener('r', () => out++); s.querySelector('p').dispatchEvent(new "
        "Event('r', {bubbles: true})); eq(out, 0, 'not composed stays inside');\n"
        "throws(() => h.attachShadow({mode: 'open'}), \"NotSupportedError: Failed to execute "
        "'attachShadow' on 'Element': Shadow root cannot be created on a host which already hosts "
        "a shadow tree.\");\n"
        "eq(h.getHTML({serializableShadowRoots: true}), '<template shadowrootmode=\"open\" "
        "shadowrootserializable=\"\"><slot name=\"s\"></slot><p><slot>f</slot></p></template><span "
        "slot=\"s\">x</span>y', 'getHTML');\n"
        "named.addEventListener('slotchange', () => { eq(named.assignedNodes().length, 0, "
        "'slotchange'); done(); }); h.firstChild.remove();</script>");
    wt_run("custom elements",
           "<body><x-a k=1></x-a><script>\n"
           "const log = []; class A extends HTMLElement { static observedAttributes = ['k']; "
           "constructor() { super(); log.push('new'); } connectedCallback() { log.push('in'); } "
           "disconnectedCallback() { log.push('out'); }\n"
           " attributeChangedCallback(n, a, b) { log.push(n + a + b); } adoptedCallback() { "
           "log.push('adopt'); } }\n"
           "customElements.define('x-a', A); const e = document.querySelector('x-a'); "
           "eq(log.join(), 'new,knull1,in', 'upgrade'); log.length = 0;\n"
           "e.setAttribute('k', 2); eq(log.join(), 'k12', 'reactions run before the call "
           "returns'); log.length = 0;\n"
           "e.remove(); new Document().append(e); eq(log.join(), 'out,adopt,in', 'adoption'); "
           "log.length = 0;\n"
           "document.body.innerHTML = '<x-a></x-a>'; eq(log.join(), 'new,in', 'fragment parsing'); "
           "ok(document.createElement('x-a') instanceof A && new A().localName === 'x-a', "
           "'constructed');\n"
           "throws(() => new (class extends HTMLElement {})(), 'TypeError: Illegal constructor');\n"
           "customElements.whenDefined('x-b').then(c => { eq(c, B, 'whenDefined'); done(); }); "
           "class B extends HTMLElement { static formAssociated = true; constructor() { super(); "
           "this.i = this.attachInternals(); this.i.setValidity({customError: true}, 'no'); } }\n"
           "customElements.define('x-b', B); const b = new B(); eq(b.i.checkValidity(), false, "
           "'internals'); eq(b.i.validationMessage, 'no', 'message'); eq(b.i.validity.customError, "
           "true, 'validity');</script>");
    wt_run("events",
           "<body onclick='n++'><button id=b><i id=i></i></button><script>\n"
           "let n = 0, order = []; for (const [t, c] of [[window, true], [document, false], [b, "
           "true], [i, false]]) t.addEventListener('t', e => order.push(e.eventPhase), c);\n"
           "i.dispatchEvent(new Event('t', {bubbles: true})); eq(order.join(), '1,1,2,3', "
           "'capture, target, bubble');\n"
           "const c = new AbortController(); b.addEventListener('click', () => n += 10, {signal: "
           "c.signal}); b.click(); c.abort(); b.click(); eq(n, 12, 'signal and inline handler');\n"
           "b.addEventListener('o', () => n = 0, {once: true}); b.dispatchEvent(new Event('o')); n "
           "= 1; b.dispatchEvent(new Event('o')); eq(n, 1, 'once');\n"
           "b.addEventListener('p', e => { e.preventDefault(); eq(e.defaultPrevented, false, "
           "'passive'); }, {passive: true}); b.dispatchEvent(new Event('p', {cancelable: true}));\n"
           "const any = AbortSignal.any([c.signal, new AbortController().signal]); ok(any.aborted "
           "&& any.reason.name === 'AbortError', 'any');\n"
           "b.onclick = () => false; const ev = new MouseEvent('click', {cancelable: true}); "
           "eq(b.dispatchEvent(ev), false, 'return false cancels');\n"
           "window.onerror = (m, u, l, col, e) => { eq(m, 'Uncaught RangeError: boom', 'onerror'); "
           "eq(e.message, 'boom', 'error object'); done(); return true; }; setTimeout(() => { "
           "throw new RangeError('boom'); });</script>");
    wt_run(
        "clones and ports",
        "<body><script>\n"
        "const o = {d: new Date(5), m: new Map([[1, new Set([2])]]), r: /x/gi, b: new "
        "Uint8Array([1, 2]), e: new RangeError('q')}; o.self = o; const c = structuredClone(o);\n"
        "ok(c.self === c && c.d.getTime() === 5 && c.m.get(1).has(2) && c.r.flags === 'gi' && "
        "c.b[1] === 2 && c.e instanceof RangeError, 'structuredClone');\n"
        "throws(() => structuredClone(() => 1), \"DataCloneError: Failed to execute "
        "'structuredClone' on 'Window': () => 1 could not be cloned.\"); throws(() => "
        "structuredClone(document.body), \"DataCloneError: Failed to execute 'structuredClone' on "
        "'Window': HTMLBodyElement object could not be cloned.\");\n"
        "const buf = new ArrayBuffer(4), {port1, port2} = new MessageChannel(); let step = 0;\n"
        "port1.onmessage = e => { eq(e.data.byteLength, 4, 'transferred'); eq(step, 1, 'later'); "
        "window.postMessage('w', '*'); }; port2.postMessage(buf, [buf]); eq(buf.byteLength, 0, "
        "'detached'); step = 1;\n"
        "window.onmessage = e => { eq(e.data, 'w', 'window'); eq(e.source, window, 'source'); "
        "eq(e.origin, 'http://example.test', 'origin'); done(); };</script>");
    TEST_DONE();
}
