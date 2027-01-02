#include "jit_answer.h"

static const int thresholds[] = {1, 2, 60, JIT_THRESHOLD};

static const struct {
    const char *name, *source;
} programs[] = {
    {"try",
     PRELUDE "function f(i){let r=0;try{const o={a:i,b:i*2};if(i%13==5)null.x;r=o.a+o.b;"
             "const p={v:r};if(i%17==3)throw p;r=p.v}catch(e){r=e.v===undefined?e.message:-e.v}"
             "finally{const q={f:r};r=q.f}return r}\n"
             "for(let i=0;i<3000;i++)add(f(i))\n"},
    {"thrown mid stretch",
     PRELUDE "let n=0;const g={get x(){if(++n%11==0)throw new Error('get'+n);return n}};\n"
             "function f(i,v){const o={a:i};const b=v.x;const p={a:o.a+b};return p.a}\n"
             "function d(i,v){const o={a:i};const s=o.a+v.y.z;const p={s};return p.s}\n"
             "for(let i=0;i<3000;i++){try{add(f(i,g))}catch(e){add(e.stack)}\n"
             "try{add(d(i,i%400==399?{}:{y:{z:1}}))}catch(e){add(e.stack)}}add(n)\n"},
    {"side effect before throw", PRELUDE
     "let n=0;const log=[];const s={set v(x){n+=x;if(x%97==0)throw x},get w(){return ++n}};\n"
     "function f(i){const o={a:i};s.v=o.a;const b=s.w;const p={a:b};return p.a+o.a}\n"
     "for(let i=1;i<3000;i++)try{add(f(i))}catch(e){add('t'+e+':'+n)}add(n)\n"},
    {"generators",
     PRELUDE "function* G(n){for(let i=0;i<n;i++){const o={a:i,b:i+1};let x=o.a+o.b;"
             "x+=yield x;const p={q:x,r:i};x=p.q-p.r;try{const u={v:x};x=u.v+1;if(i%9==4)yield x;"
             "if(i%31==30)throw {e:x}}catch(z){yield -z.e}finally{const w={f:x};x=w.f*2}yield x}}\n"
             "for(let r=0;r<60;r++){const it=G(70);let v=it.next(),k=0;"
             "while(!v.done){add(v.value);v=it.next(k++%5)}}\n"
             "function* H(i){const a=yield i;const o={a,b:i};const s=o.a*2+o.b;const p={s};"
             "if(i%97==96)throw new Error('h'+p.s);return p.s}\n"
             "for(let i=0;i<3000;i++){const it=H(i);add(it.next().value);"
             "try{add(it.next(i%700==699?.5:i).value)}catch(e){add(e.stack)}}\n"},
    {"async",
     PRELUDE "async function A(n){let t=0;for(let i=0;i<n;i++){const o={a:i,b:2};let v=o.a*o.b;"
             "if(i%50==0)await 0;try{const p={v};v=p.v+1;if(i%41==40)await Promise.reject(v);"
             "const q={w:v};t=t+q.w|0}catch(e){const c={e};t=t-c.e|0}}return t}\n"
             "for(let r=0;r<12;r++)A(400).then(add);0\n"},
    {"loop closures", PRELUDE
     "function f(n){const R=[];let s=0;for(let i=0;i<n;i++){const g=()=>i,u={g};s+=u.g();"
     "if(i%7==0)R.push(g)}for(const g of R)s=s*3+g()|0;return s}\n"
     "function w(n){let s=0;for(let i=0;i<n;i++){let x=i;const inc=()=>++x;inc();i+=0;s+=x+inc()}"
     "return s}\n"
     "for(let r=0;r<200;r++){add(f(60));add(w(60))}\n"},
    {"accessors and proxy", PRELUDE
     "let n=0;const t={k:1,v:2};const P=new Proxy(t,{get(o,k){n++;return k in o?o[k]:n},"
     "set(o,k,v){n+=2;o[k]=v;return true}});\n"
     "const A={k:0,get v(){return ++n}};\n"
     "function f(i,q){const o={a:i};const x=q.k;const p={x,y:o.a};const r=p.x+p.y;q.k=r&7;"
     "const s={r};const y=q.v;return s.r+','+y}\n"
     "for(let i=0;i<6000;i++){add(f(i,i<2000||i%500<400?t:P));if(i>3000)add(f(i,A));add(n)}\n"},
    {"type change", PRELUDE
     "function f(a,b){const o={x:a,y:b};const s=o.x+o.y,m=o.x*o.y,d=o.x-o.y;const p={s,m,d};"
     "const u=p.s,v=p.m,w=p.d;return u+'|'+v+'|'+w}\n"
     "const odd=[1.5,'7',null,undefined,true,-0,NaN,2147483647,-2147483648,[2],"
     "{valueOf(){return 3}},{toString(){return 's'}},Infinity];\n"
     "for(let r=0;r<12;r++)for(let i=0;i<400;i++){const late=r>6&&i>=300;"
     "add(f(late?odd[(i+r)%13]:i,late&&i%3==0?odd[i%13]:r))}\n"},
    {"mixed bigint",
     PRELUDE "function f(a,b){const o={x:a};const s=o.x+b;const p={s};return p.s-o.x}\n"
             "for(let i=0;i<3000;i++)try{add(f(i%600==599?10n:i,i%700==699?1n:2))}"
             "catch(e){add(e.name+e.message)}\n"},
    {"numbers", PRELUDE
     "function f(a,b){const o={a,b};const s=o.a+o.b,m=o.a*o.b,d=o.a-o.b;const p={s,m,d};"
     "return 1/p.s+','+1/p.m+','+1/p.d+','+p.m%7+','+(p.s|0)+','+(p.m>>>0)+','+Object.is(p.m,-0)}\n"
     "const e=[0,-0,1,-1,NaN,2147483647,-2147483648,65536,46341,1e300,.5,-Infinity];\n"
     "for(let i=0;i<3000;i++){add(f(i,i));add(f(e[i%12],e[(i*5+1)%12]))}\n"
     "function c(n){let x=2147483600;for(let i=0;i<n;i++){const o={x};x=o.x+1}return x}\n"
     "for(let r=0;r<300;r++)add(c(100))\n"},
    {"typed arrays and strings", PRELUDE
     "const ia=new Int32Array(8),ua=new Uint8ClampedArray(8),fa=new Float32Array(8);\n"
     "function f(i,s){const o={i,s};const k=o.i&7;ia[k]=o.i*65537;ua[k]=o.i-100;fa[k]=o.i*.5;"
     "const q={k};const a=ia[q.k],b=ua[q.k],c=fa[q.k];const t={s:o.s};const d=t.s.charCodeAt(i%9),"
     "l=t.s.length;const w={a,b,c,d,l};return w.a+','+w.b+','+w.c+','+w.d+','+w.l}\n"
     "for(let i=0;i<6000;i++)add(f(i,i<4000||i%3?'abcdefghij':'\\u1234x'+i))\n"},
    {"arrays of things",
     PRELUDE "function f(i){const o={a:i};const a=[o.a,o.a+1];const b=[];b.push(o.a);"
             "const g=()=>a;return g().join()+b+o.a}\n"
             "function g(i){const a=[i];const o={v:i};a.push(o.v);const p={a};if(i%5==0)null.q;"
             "return p.a.length+':'+a}\n"
             "for(let i=0;i<3000;i++){add(f(i));try{add(g(i))}catch(e){add(a_(e))}}\n"
             "function a_(e){return e.stack}\n"},
    {"stack overflow and tdz", PRELUDE
     "function r(n){const o={n,m:n+1};const k=o.m-o.n;return n?r(n-k)+k:0}\n"
     "for(let i=0;i<200;i++)add(r(100));try{r(1e7)}catch(e){add(e.name)}\n"
     "function t(i){const o={i};const v=o.i+1;if(i%500==499){const g=()=>z;g();let z=v}return v}\n"
     "for(let i=0;i<3000;i++)try{add(t(i))}catch(e){add(e.stack)}\n"},
    {"escape late", PRELUDE
     "let kept;function f(i){const o={a:i,n:{b:i}};const x=o.n.b+o.a;const u={x};const y=u.x+1;"
     "if(i%211==210){const e={a:y};kept=()=>e}return y}\n"
     "for(let i=0;i<4000;i++){add(f(i));if(kept){add(kept().a);kept=0}}\n"},
    {"live variables redone",
     PRELUDE "function f(i,v){let x=i,y=1;const o={a:x};x=o.a+1;y=y+o.a;const z=v.k.n;"
             "const p={z};return x+','+y+','+p.z}\n"
             "function g(i,v){let t=i;for(let j=0;j<4;j++){const o={t};t=o.t+1;t=t+v.n;const q={t};"
             "t=q.t}return t}\n"
             "const ok={k:{n:1},n:1};\n"
             "for(let i=0;i<6000;i++){const late=i>2500&&i%61==0;"
             "try{add(f(i,late?(i%2?{}:{k:{n:.5}}):ok))}catch(e){add(e.name)}"
             "add(g(i,late?{n:'s'}:ok))}\n"},
    {"stored before failing",
     PRELUDE "const G={n:0},A=[0,0];let W=0;\n"
             "function f(i,v){const w={i};const j=w.i;const o={a:j};G.n+=1;const y=v.k.n;const "
             "r=y+o.a;return r+G.n}\n"
             "function g(i,v){const o={a:i};A[i&1]+=1;const y=v.k.n;const r=y+o.a;return r}\n"
             "function h_(i,v){const o={a:i};W=W+1;const y=v.k.n;const r=y+o.a;return r+W}\n"
             "const ok={k:{n:1}};\n"
             "for(let i=0;i<6000;i++){const v=i>2500&&i%61==0?(i%2?{}:{k:{n:.5}}):ok;"
             "try{add(f(i,v))}catch(e){add(e.name)}try{add(g(i,v))}catch(e){add(e.name)}}\n"
             "add(G.n+','+A+','+W)\n"},
};

/**
 * Run a program with a threshold and with melting allowed or not.
 * @param i (size_t)
 * @param threshold (int)
 * @param melts (int)
 * @param a (Arena*)
 * @return (Str)
 */
static Str run_with(size_t i, int threshold, int melts, Arena* a) {
    jit_melts = melts;
    Str s     = answer(str_c(programs[i].source), (Run){.threshold = threshold}, a);
    jit_melts = JIT_MELTS;
    return s;
}

/**
 * Compare each program interpreted and compiled with and without melting, and see it melted.
 * @return (int)
 */
int main(void) {
    unsetenv("JS_JIT");
    js_runtime_free(js_runtime_new());
#if (defined(__aarch64__) || (defined(__x86_64__) && defined(__linux__))) && !defined(NO_JIT)
    CHECK(jit_threshold > 0);
    if (!jit_threshold)
        TEST_DONE();
#else
    printf("skipped: no JIT in this build\n");
    return 0;
#endif
    setenv("JS_GC_STRESS", "0", 1);
    for (size_t i = 0; i < ARRAY_LEN(programs); i++) {
        Arena a  = {0};
        Str want = run_with(i, 0, 0, &a);
        CHECK(want.p != NULL);
        u32 melted = 0;
        for (size_t k = 0; k < ARRAY_LEN(thresholds); k++) {
            CHECK_STR(run_with(i, thresholds[k], 0, &a), want);
            u32 before = jit_melted;
            Str got    = run_with(i, thresholds[k], JIT_MELTS, &a);
            melted += jit_melted - before;
            if (!str_eq(got, want))
                printf("mismatch: %s, threshold %d\n", programs[i].name, thresholds[k]);
            CHECK_STR(got, want);
        }
        setenv("JS_GC_STRESS", "101", 1);
        Run busy = {.threshold = 60, .poll = true, .collect = 3};
        CHECK_STR(answer(str_c(programs[i].source), busy, &a), want);
        setenv("JS_GC_STRESS", "0", 1);
        printf("%-28s %u stretches melted\n", programs[i].name, melted);
        CHECK(melted > 0);
        arena_free(&a);
    }
    printf("%u stretches melted in all\n", jit_melted);
    TEST_DONE();
}
