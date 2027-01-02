#include "web_test.h"

/**
 * Test storage, databases, locks, workers and the SVG DOM from script.
 * @return (int)
 */
int main(void) {
    wt_run(
        "named properties of Storage",
        "<body><script>\n"
        "const s = localStorage; s.clear(); eq(Object.defineProperty(s, 'x', {value: 1}), s, "
        "'defineProperty'); eq(s.getItem('x'), '1', 'goes through the setter');\n"
        "Object.defineProperty(s, 9, {value: 'nine'}); eq(s.getItem('9'), 'nine', 'integer keys "
        "are names'); eq(s[9], 'nine', 'and read back');\n"
        "let threw = 0; try { Object.defineProperty(s, 'y', {get() {}}); } catch (e) { threw = e "
        "instanceof TypeError; } eq(threw, true, 'no accessors');\n"
        "Storage.prototype.p = 'proto'; s.p = 'own'; eq(s.p, 'proto', 'the prototype hides an "
        "item'); eq(s.getItem('p'), 'own', 'which is there'); eq(delete s.p, true, 'delete'); "
        "eq(s.getItem('p'), 'own', 'does not reach a hidden item'); delete Storage.prototype.p;\n"
        "eq(Object.keys(s).join(), '9,p,x', 'keys'); s.clear(); eq(s.length, 0, 'clear'); "
        "done();</script>");
    wt_run("href of a base element",
           "<head><base href=sub/><body><script>\n"
           "const b = document.querySelector('base'); eq(document.baseURI, b.href, 'same as "
           "baseURI'); eq(b.href, new URL('sub/', location.href).href, 'resolved');\n"
           "b.removeAttribute('href'); ok(b.href.startsWith('http://example.test/dir/page.html'), 'the document without one'); "
           "done();</script>");
    wt_run("prototypes of the global",
           "<body><i id=named></i><script>\n"
           "for (let o = window; o; o = Object.getPrototypeOf(o)) eq(Reflect.setPrototypeOf(o, "
           "{}), false, 'fixed prototype');\n"
           "const wp = Object.getPrototypeOf(Window.prototype); eq(wp.named, named, 'named "
           "access'); eq(Reflect.defineProperty(wp, 'q', {value: 1}), false, 'define'); "
           "eq(Reflect.deleteProperty(wp, 'named'), false, 'delete'); "
           "eq(Reflect.preventExtensions(wp), false, 'extensible');\n"
           "Object.defineProperty(window, 'origin', {value: 3, configurable: true}); eq(origin, 3, "
           "'a replaceable attribute can be redefined'); done();</script>");
    wt_run("elements named like interfaces",
           "<body><i id=Image></i><i id=Node></i><i id=Zed></i><form name=Option></form><script>\n"
           "eq(typeof Image, 'function', 'Image'); eq(typeof window.Node, 'function', 'Node'); "
           "ok(new Option instanceof HTMLOptionElement, 'Option'); eq(Zed, window.Zed, 'Zed'); "
           "eq(Zed.id, 'Zed', 'named access');\n"
           "ok('Image' in window, 'in'); delete window.Image; eq(Image.id, 'Image', 'once the "
           "interface is deleted'); done();</script>");
    wt_run("IndexedDB",
           "<body><script>\n"
           "const p = r => new Promise((a, b) => { r.onsuccess = () => a(r.result); r.onerror = () "
           "=> b(r.error); });\n"
           "(async () => { const o = indexedDB.open('d', 2); let from; o.onupgradeneeded = e => { "
           "from = e.oldVersion; const s = o.result.createObjectStore('s', {keyPath: 'id', "
           "autoIncrement: true}); s.createIndex('n', 'n', {unique: true}); s.createIndex('t', "
           "'t', {multiEntry: true}); };\n"
           "const db = await p(o); eq(from, 0, 'upgrade from'); eq(db.version, 2, 'version');\n"
           "let t = db.transaction('s', 'readwrite'), s = t.objectStore('s'); eq(await p(s.add({n: "
           "'a', t: [1, 2]})), 1, 'generated key'); await p(s.put({id: 7, n: 'b', t: [2]})); "
           "eq(await p(s.add({n: 'c', d: new Date(5)})), 8, 'the generator follows');\n"
           "const bad = s.add({n: 'a'}); bad.onerror = e => { e.preventDefault(); "
           "e.stopPropagation(); }; await new Promise(r => bad.addEventListener('error', r)); "
           "eq(bad.error.name, 'ConstraintError', 'unique');\n"
           "await new Promise(r => t.oncomplete = r); t = db.transaction('s'); s = "
           "t.objectStore('s'); eq((await p(s.getAll())).map(x => x.id).join(), '1,7,8', "
           "'getAll'); eq(await p(s.index('t').count(2)), 2, 'multiEntry');\n"
           "eq((await p(s.index('n').getAllKeys(IDBKeyRange.bound('a', 'c', true)))).join(), "
           "'7,8', 'range'); eq((await p(s.get(8))).d.getTime(), 5, 'clone');\n"
           "const seen = []; await new Promise(r => { s.openCursor(null, 'prev').onsuccess = e => "
           "{ const c = e.target.result; if (!c) return r(); seen.push(c.key); c.continue(); }; "
           "}); eq(seen.join(), '8,7,1', 'cursor backwards');\n"
           "t = db.transaction('s', 'readwrite'); t.objectStore('s').clear(); t.abort(); await new "
           "Promise(r => t.onabort = r); eq(await p(db.transaction('s').objectStore('s').count()), "
           "3, 'abort undoes');\n"
           "db.close(); await p(indexedDB.deleteDatabase('d')); eq((await "
           "indexedDB.databases()).length, 0, 'deleted'); done(); })().catch(e => { ok(false, "
           "String(e.stack)); done(); });</script>");
    wt_run("console methods for a profiler",
           "<body><script>for (const n of ['timeStamp', 'profile', 'profileEnd']) "
           "eq(console[n]('x'), undefined, n); done();</script>");
    wt_run("locks", "<body><script>\n"
                    "const log = []; let free; const L = navigator.locks; L.request('a', () => new "
                    "Promise(r => free = r)).then(() => log.push('first over'));\n"
                    "L.request('a', {mode: 'shared'}, () => log.push('s1')); L.request('a', {mode: "
                    "'shared'}, () => log.push('s2'));\n"
                    "L.request('a', {ifAvailable: true}, l => { eq(l, null, 'not available'); "
                    "return L.query(); }).then(q => { eq(q.held.length, 1, 'held'); "
                    "eq(q.pending.length, 2, 'pending'); free();\n"
                    "return L.request('a', () => { eq(log.join(), 'first over,s1,s2', 'order'); "
                    "done(); }); }).catch(e => { ok(false, String(e)); done(); });</script>");
    wt_run("a worker",
           "<body><script>\n"
           "const w = new Worker(URL.createObjectURL(new Blob(['onmessage = e => { "
           "navigator.locks.request(\"k\", () => { postMessage([e.data.byteLength, typeof "
           "document, self.name]); return new Promise(() => {}); }); }'])), {name: 'n'});\n"
           "const b = new ArrayBuffer(3); w.postMessage(b, [b]); eq(b.byteLength, 0, 'moved'); "
           "w.onerror = e => { ok(false, e.message); done(); };\n"
           "w.onmessage = e => { eq(e.data.join(), '3,undefined,n', 'answer'); "
           "navigator.locks.request('k', () => done()); w.terminate(); };</script>");
    wt_run("a form out of a body",
           "<body><script>new Response(new URLSearchParams('a=b+c&d=%2B')).formData().then(f => { "
           "eq([...f].join(), 'a,b c,d,+', 'entries'); done(); });</script>");
    wt_run("a shared worker",
           "<body><script>\n"
           "const u = URL.createObjectURL(new Blob(['let n = 0; onconnect = e => "
           "e.ports[0].postMessage([++n, name, typeof DedicatedWorkerGlobalScope])']));\n"
           "const a = new SharedWorker(u, 'x'); a.port.onmessage = e => { eq(e.data.join(), "
           "'1,x,undefined', 'first'); const b = new SharedWorker(u, {name: 'x'}); "
           "b.port.onmessage = e => { eq(e.data[0], 2, 'the same worker'); \n"
           "const c = new SharedWorker(u, 'y'); c.port.onmessage = e => { eq(e.data[0], 1, "
           "'another name, another worker'); done(); }; }; };</script>");
    wt_run(
        "SVG attributes as objects",
        "<body><svg id=s class=k viewBox='0 0 40 20'><g id=g transform='translate(1,2) "
        "scale(3)'/><rect id=r width='50%' x='1in'/><a id=a xlink:href='#q'/></svg><script>\n"
        "eq(s.className.baseVal, 'k', 'className'); ok(s.className instanceof SVGAnimatedString, "
        "'type'); eq(a.href.baseVal, '#q', 'href'); eq(r.ownerSVGElement, s, 'owner');\n"
        "eq(r.x.baseVal.value, 96, 'inches'); eq(r.width.baseVal.value, 20, 'percent of the "
        "viewBox'); r.x.baseVal.value = 48; eq(r.getAttribute('x'), '0.5in', 'keeps its unit');\n"
        "const l = g.transform.baseVal; eq(l.length, 2, 'list'); const m = l.consolidate().matrix; "
        "eq([m.a, m.d, m.e, m.f].join(), '3,3,1,2', 'consolidate'); "
        "eq(g.getAttribute('transform'), 'matrix(3, 0, 0, 3, 1, 2)', 'written back');\n"
        "s.viewBox.baseVal.width = 80; eq(s.getAttribute('viewBox'), '0 0 80 20', 'viewBox'); "
        "const p = document.createElementNS(s.namespaceURI, 'path'); p.setAttribute('d', 'M0 0L3 "
        "4'); eq(p.getTotalLength(), 5, 'length of a loose path'); done();</script>");
    TEST_DONE();
}
