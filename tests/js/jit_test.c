#include "jit_answer.h"

static const int thresholds[] = {0, 1, 60, JIT_THRESHOLD};

static const struct {
    const char *source, *want;
} programs[] = {
    {PRELUDE
     "function t(i){let k='q';let o={a:i,b:i>5?i:\"s\",[k]:3,c:{d:[i,...[1,2],,4]},e(){return "
     "1},get f(){return 2}};let p={x:g(i),y:i*1.5,z:\"a\"+i};return "
     "JSON.stringify([o,p,[i,g(i),i]])+Object.keys(o)}\n"
     "function g(i){return i==1700?{valueOf(){return 3}}:i}\n"
     "function u(i){return {a:i+1,b:i|0,c:i*2}}\n"
     "for(let i=0;i<4000;i++){const s=t(i)+JSON.stringify(u(i==3000?\"zz\":i==3500?1.5:i));for(let "
     "j=0;j<s.length;j++)h=(h*31+s.charCodeAt(j))|0}\n",
     "-1151365077"},
    {PRELUDE
     "class P{x=1;#y=2;constructor(a){this.a=a;if(a==2100)throw new Error(\"in P\")}get y(){return "
     "this.#y}static s=5}\n"
     "class Q extends "
     "P{z=this.x+3;['c'+1]=9;4=7;constructor(b){super(b);this.b=b;if(b==2000)return {odd:1}}}\n"
     "class R extends Q{}\n"
     "class E2 extends Error{constructor(m){super(m);this.extra=1}}\n"
     "class A2 extends Array{f=1;constructor(...a){super(...a);this.k=2}}\n"
     "function "
     "F(a,b,c,d,e,f){this.a=a;this.b=b;this.c=c;this.d=d;this.e=e;this.f=f;if(a%7==0)this.g=1}\n"
     "class Bad{x=(()=>{if(Bad.n++==1800)throw new Error(\"fieldfail\");return 1})();static n=0}\n"
     "for(let i=0;i<4000;i++){\n"
     " try{add(JSON.stringify(new P(i))+new P(i==2100?1:i).y+JSON.stringify(new "
     "Q(i))+JSON.stringify(new R(i)))}catch(e){add(e.stack)}\n"
     " try{new Bad}catch(e){add(e.stack);0}\n"
     " add(JSON.stringify(new F(i,2,3)));\n"
     " if(i==1900)F.prototype={get zz(){return 1},toJSON(){return 'np'}};\n"
     " if(i==1950)F.prototype=3;\n"
     " const a=new A2(1,2,3);add(a.length+\"|\"+a.f+a.k+a.constructor.name+new "
     "E2(\"m\").message+new E2(\"q\").extra);\n"
     " add(Object.keys(Reflect.construct(P,[1],F)).join()+(Object.getPrototypeOf(Reflect.construct("
     "P,[1],F))===Object.prototype));\n"
     "}\n",
     "870241573"},
    {PRELUDE
     "function sum(a){let t=0;for(const x of a){if(x===3)continue;if(x==='stop')break;t=t+x}return "
     "t}\n"
     "function des(a){const [p,,q=5,...r]=a;let [x,y]=a;return p+'|'+q+'|'+r+'|'+x+y}\n"
     "function wr(a,b,c){return "
     "((a+b+c)|0)+'|'+((a*3+b)|0)+'|'+((a-b-1)>>1)+'|'+((a+b)&255)+'|'+((a+b)>>>0)+'|'+((a+1)^b)+'|"
     "'+(a+b)}\n"
     "function eq(a,b){return (a==='abc')+'|'+(a===b)+'|'+(a!=='x'+b)+'|'+(b===a?1:2)+'|'+(a==b)}\n"
     "function cat(a,b){return a+b+(b+a)+`${a}-${b}${a}`}\n"
     "const "
     "vals=['abc','a'+'bc',1,2147483647,-2147483648,1.5,null,undefined,true,'x','\\u1234w','a "
     "longer string that is more than twentyfour',NaN,-0,12345,-7,{toString(){return 'T'}}];\n"
     "const its=[[1,2,3,4],[1,,3],[],['a','stop','b'],new "
     "Set([1,2]),'hey',{*[Symbol.iterator](){yield 1;yield 2;yield 3}},[1.5,2.5],new "
     "Map([[1,2]]),new Int8Array([5,6])];\n"
     "for(let i=0;i<5000;i++){\n"
     " const a=vals[i%17],b=vals[(i*7+3)%17];\n"
     " add(sum(its[i%10]));add(des(its[(i*3)%10]));add(eq(a,b));add(cat(a,b));\n"
     " add(wr(i*429496,2147483647-i,i));if(i%50==0)add(wr(a,b,i));\n"
     " let k='';for(const p in "
     "{a:1,b:i,3:4})k+=p;add(k);add(Object.keys({x:1,y:2,[i]:3})+Object.entries({u:i,v:'2'})+"
     "Object.values({m:a}));\n"
     "}\n"
     "Array.prototype.q=1;{let k='';for(const p in [1,2])k+=p;for(const p in "
     "{z:1})k+=p;add(k)}delete Array.prototype.q;Object.prototype.w=2;for(const p in "
     "{z:1})add(p);delete Object.prototype.w;\n"
     "function mut(){const a=[1,2,3];let n=0;for(const x of "
     "a){n+=x;if(a.length<20)a.push(x+1)}return n}for(let i=0;i<3000;i++)add(mut());\n"
     "const "
     "old=Array.prototype[Symbol.iterator];Array.prototype[Symbol.iterator]=function*(){yield "
     "9;yield "
     "8};add(sum([1,2]));add(des([1,2,3]));Array.prototype[Symbol.iterator]=old;add(sum([1,2]));\n"
     "const big=[];big[5000000]=1;let c=0;for(const x of big)if(++c>10)break;add(c);\n",
     "1517245790"},
    {PRELUDE
     "const mix=x=>{h=(h*31+(typeof "
     "x==='number'?x|0:String(x).length+String(x).charCodeAt(0)))|0};\n"
     "class A{#p=1;y=2;set v(x){this._v=x;mix(x)}get v(){return "
     "this._v}constructor(q){this.q=q}inc(){this.#p++;return this.#p}}\n"
     "class B extends A{z=3;#p2=5;get w(){return this.#p2}}class C extends A{y=9;t=4}\n"
     "function touch(o,i){o.v=i;o.n=(o.n||0)+1;o.y+=i;mix(o.v);mix(o.y);mix(o.n)}\n"
     "for(let i=0;i<3000;i++){const l=[new A(i),new B(i),new C(i),{v:1,y:2},Object.create({set "
     "v(x){mix(x+1)},get v(){return 7},y:1})];for(const o of "
     "l){touch(o,i);touch(o,i);mix(Object.keys(o).join())}\n"
     " if(i===1000)Object.defineProperty(A.prototype,'v',{set(x){this._v=x*2;mix(-x)},configurable:"
     "true,get(){return this._v}});\n"
     " if(i===2000)Object.defineProperty(A.prototype,'v',{set:undefined,configurable:true});\n"
     " mix(l[1].inc()+l[1].w)}\n"
     "(function(){'use strict';function s(o,x){o.v=x}for(let i=0;i<50;i++)for(const o of[new "
     "A(1),new "
     "B(2),Object.freeze({v:1}),Object.preventExtensions({})])try{s(o,i)}catch(e){mix(e.message)}})"
     "();\n"
     "const arrp=Object.create([1,2]);function L(o,n){o.length=n;return o.length}for(let "
     "i=0;i<40;i++){mix(L(arrp,i));mix(L([1,2,3],i));mix(L({},i))}\n"
     "Object.defineProperty(Object.prototype,'late',{set(x){mix(x+99)},configurable:true});"
     "function lt(o,x){o.late=x;return 'late' in o&&Object.keys(o).length}for(let "
     "i=0;i<40;i++){mix(lt({},i));mix(lt([],i));mix(lt({a:1},i));if(i==20)delete "
     "Object.prototype.late}\n"
     "class D{constructor(o){return o}}class E extends D{#z=1;static has(o){return #z in "
     "o}}for(let i=0;i<30;i++){const o={};new E(o);mix(E.has(o)?1:0);try{new "
     "E(o)}catch(e){mix(e.message)}try{new E(Object.freeze({}))}catch(e){mix(e.message)}}\n",
     "1034879767"},
    {PRELUDE
     "function thr(i){if(i%5==0)throw new TypeError('t'+i);return i}\n"
     "function fin(i){try{return thr(i)}catch(e){return e.message}finally{add('f')}}\n"
     "function nest(i){for(let "
     "k=0;k<3;k++){try{if(k==1)continue;add(thr(i+k))}catch(e){if(k==2)break;add(e)}finally{add(k)}"
     "}return i}\n"
     "function* g(n){let s=0;try{for(let i=0;i<n;i++)s+=yield i+s}finally{add('g'+s)}return s}\n"
     "function sp(a,b,...r){return [b,...r,a].join()+arguments.length}\n"
     "const bound=sp.bind(null,1),o={get v(){return this.w|0},set v(x){this.w=x+1},['m'](){return "
     "super.toString===Object.prototype.toString}};\n"
     "const fa=new Float64Array(4),ia=new Int8Array(4),ua=new Uint32Array(2);\n"
     "for(let "
     "i=0;i<2500;i++){add(fin(i));add(nest(i));add(sp(...[i,2,3])+bound(i)+sp.call(0,i)+sp.apply("
     "null,[i,i]));\n"
     "const "
     "it=g(3);add(it.next().value+it.next(i).value+(i%3?it.return(7).value:it.next(2).value));o.v="
     "i;add(o.v);add(o.m());\n"
     "fa[i&3]=i/"
     "3;ia[i&3]=i;ua[i&1]=-i;fa[9]=1;add(fa[i&3]+ia[(i+1)&3]+ua[i&1]+String(fa[9])+ia[-1]);\n"
     "const a=[i%7,3,i%5,1,9,2.5].sort((x,y)=>x-y);a[8]=i;delete "
     "a[1];add(a);add([i,{k:i%3},{k:1}].slice(1).sort((x,y)=>x.k-y.k).map(x=>x.k));\n"
     "let "
     "[p,{q=i}={},...r]=[i,,3,4];add(p+q+r);add(`${i%4===0}${-i%3}${1/"
     "(-i%2)}${i**2}${~i}${i<<30}${i>>>31}`);\n"
     "switch(i%4){case 0:add('z');case 1:add('o');break;case '2':add('no');default:add('d')}\n"
     "if(i%100==0)eval('var ev=i;add(ev+typeof ev)');add(typeof "
     "nope);try{nope}catch(e){add(e.message)}try{tdz;let tdz}catch(e){add(e.message)}}\n"
     "(async()=>{let s=0;for(let i=0;i<400;i++){s+=await i;try{await "
     "Promise.reject(i)}catch(e){s-=e/2}}add(s)})();\n"
     "function rec(n){return n?rec(n-1)+1:0}add(rec(3000));try{(function "
     "f(){f()})()}catch(e){add(e.name+e.message)}\n",
     "-1527059150"},
    {PRELUDE
     "class K{get v(){return 'get'}set "
     "v(x){add('set'+x)}}K.prototype.w='proto';K.prototype.m=function(){return 'pm'};\n"
     "const own=()=>({p:1,v:2,w:3,m(){return 'om'}}),inh=()=>Object.assign(new K,{z:5,y:6});\n"
     "function read(o,n){n=n+1;return n+'|'+o.v+'|'+o.w+'|'+o.m()+'|'+o.none}\n"
     "function write(o,n){n=n*2;o.v=n;o.w=n;o.late=n;return n}\n"
     "for(let round=0;round<30;round++){\n"
     " for(let i=0;i<200;i++){const o=own();add(read(o,i));add(write(o,i))}\n"
     " for(const mk of[inh,own,()=>new K,()=>Object.create(own()),()=>[1],inh])for(const n "
     "of[1,'s',1.5,undefined]){\n"
     "  const a=mk();if(!a.m)a.m=()=>9;add(read(a,1));add(read(a,n));const "
     "b=mk();add(write(b,1));const c=mk();add(write(c,n));add(JSON.stringify([a,b,c]))}\n"
     "}\n",
     "2092788320"},
    {PRELUDE "let T=0;const O={x:1,y:2};let s='function f(o){let t=0;';\n"
             "for(let i=0;i<900;i++)s+=`t+=o.x+O.y+T;T=T+${i}&1023;o.x=o.x+1&7;`;\n"
             "(0,eval)(s+'return t}');for(let i=0;i<40;i++)add(f(O)+T);for(let "
             "i=0;i<9;i++)add(f({y:i,x:i}));"
             "add(T)\n",
     "983628367"},
    {PRELUDE "let g=1;class A{x=g+1;y=[g]}function mk(n){let s=0;for(let i=0;i<n;i++)s+=new "
             "A().y.length;return s}\n"
             "add(mk(20000));g='s';for(let i=0;i<50;i++)mk(3);add(new A().x);\n"
             "g={valueOf(){return .5}};add(mk(20000));add(new A().x);\n"
             "g=1n;try{mk(5)}catch(e){add(e.message)}\n",
     "-1055433832"},
    {PRELUDE
     "for(let ni=6;ni<20;ni++)for(let nd=1;nd<6;nd++){let s='',r='';\n"
     "for(let k=0;k<ni;k++){s+=`let i${k}=p+${k};`;r+=`+i${k}`}\n"
     "for(let k=0;k<nd;k++){s+=`let d${k}=p*1.5+${k}.25;`;r+=`+d${k}`}\n"
     "const f=new Function('p',s+`let a=i0<i1,b=i2>=i1,c=i3<=i1,d=p===p,e=!p;return[a,b,c,d,e,"
     "0${r}].join()`);for(let q=0;q<200;q++){const v=f(1);if(q%99==0)add(v)}}\n",
     "1777381578"},
    {PRELUDE
     "function n(s){let t=0,i=0;for(;;){const c=s.charCodeAt(i++);if(c!==c)return t;t+=c}}\n"
     "function m(v){return Math.floor(v)+Math.abs(v)+Math.max(v,1)+Math.sqrt(v)}\n"
     "for(let i=0;i<9000;i++)n('abc');for(let i=0;i<9000;i++)m(i);\n"
     "for(let i=0;i<9000;i++){const v=[i,'7',null,i/3,[4],undefined,true][i%7];"
     "if(i%500<7)add(n('x'+v)+'|'+m(v));else m(v)}\n",
     "-101648411"},
    {PRELUDE
     "function a(x){return -x}function b(x,y){let z=-x;z=-z;return y>x?-z:z}\n"
     "function c(x){let t=0;for(let i=1;i<9;i++)t+=-i*x-(-x);return -t}\n"
     "for(let i=1;i<3000;i++)add(a(i)+b(i,i%5)+c(i));\n"
     "for(const v of[0,-0,1.5,'4',null,-2147483648,2147483647,NaN,3n])try{add(1/Number(a(v)));"
     "add(b(v,2));add(c(v))}catch(e){add(e.message)}\n",
     "2033585811"},
    {PRELUDE
     "const U=new Uint8Array([0,7,9]);\n"
     "function p(i,q){const m=Math.max(i&1,U[i%3]),n=Math.min(m,5);return [m+q,m*q,m===0,n<q,-m]}\n"
     "function l(k,q){let m=0,s=0;for(let i=0;i<k;i++){m=Math.max(m,U[i%3]);s+=m*q}return s+m}\n"
     "for(let i=0;i<2000;i++)add(p(i,i%9<8?i%5:i/3)+'|'+l(i%7,i%9<8?i%3:.5))\n",
     "-1733890303"},
    {PRELUDE
     "let k=0,sum=0;const R=[1,2,3,4,5,6].map(()=>new FinalizationRegistry(v=>{k++;sum+=v.n}));\n"
     "(async()=>{for(let r=0;r<6;r++){(()=>{for(let i=0;i<3000;i++)R[r].register({i},{n:1})})();"
     "for(let i=0;i<60000;i++)new Array(40).fill(i);await 0;await 0}add(k===sum&&k>0)})();0\n",
     "3569038"},
    {PRELUDE "function rd(o){return o.q}function wr(o){o.q=o.q;return 1}function mk(){return "
             "class{constructor(){this.p=1;this.q=2}}}\n"
             "function warm(){const C=mk();let t=0;for(let i=0;i<900;i++){const o=new "
             "C;t+=rd(o)+wr(o)}return t}\n"
             "for(let r=0;r<9;r++){add(warm());for(let i=0;i<300;i++)add([i,'k'+i]);\n"
             "for(const v "
             "of['','abc','xabcdefghijklmnopqrstuvw'.slice(1),0n,-1n,1n<<99n,Symbol('q')]){add(rd("
             "v));add(wr(v))}}\n",
     "852576506"},
    {PRELUDE "const kinds=[0,1,2,3].map(k=>class{constructor(){this.c=k}});function "
             "bump(o){o.n=1;return Object.keys(o).length}\n"
             "let t=0;for(let i=0;i<20000;i++){const o=new "
             "kinds[i&3];if(i%16>11)Object.preventExtensions(o);t+=bump(o)}add(t)\n",
     "48726158"},
    {PRELUDE
     "function rd(a,i){return a[i]}function wr(a,i,v){a[i]=v;return a.length}function "
     "sw(a,i,v){'use strict';a[i]=v;return a.length}\n"
     "for(let i=0;i<9000;i++)rd([1,2,3],i%3)+wr([1,2,3],i%3,i)+sw([1,2,3],i%3,i);\n"
     "for(let r=0;r<30;r++){for(const a of[[1,,3],Array(3),[,],[],[1,2,3]]){\n"
     "for(let i=0;i<5;i++)add(typeof "
     "rd(a,i)+rd(a,i)+(rd(a,i)===undefined));add(wr(a,1,r));add(wr(a,6,r));add(sw(a,9,r));add("
     "Object.keys(a))}\n"
     "Array.prototype[1]='p';add(rd([1,,3],1));add(rd([1],1));delete "
     "Array.prototype[1];add(rd([1,,3],1));\n"
     "const z=Object.freeze([1,2]);add(wr(z,0,9)+wr(z,2,9));for(const i "
     "of[0,2])try{sw(z,i,9)}catch(e){add(e.message)}add(z);\n"
     "const "
     "p=Object.preventExtensions([1,,3]);add(wr(p,1,9)+wr(p,0,8));try{sw(p,1,9)}catch(e){add(e."
     "name)}add(Object.keys(p)+p);\n"
     "Object.defineProperty(Array.prototype,1,{set(v){add('set'+v)},get(){return'got'},"
     "configurable:true});add(wr([1,,3],1,5)+wr([1],1,6)+rd([1,,3],1));delete Array.prototype[1]}\n"
     "class G{}let "
     "n=0;Object.defineProperty(G.prototype,'v',{get(){return'a'+n},configurable:true});\n"
     "function gv(o){return o.v}const one=new G;for(let i=0;i<9000;i++)gv(one);\n"
     "for(let "
     "r=0;r<60;r++){n=r;add(gv(one));if(r%4==0)Object.defineProperty(G.prototype,'v',{get(){return'"
     "b'+r},configurable:true});\n"
     "if(r%4==1)Object.defineProperty(G.prototype,'v',{value:r,configurable:true});if(r%4==2)"
     "delete G.prototype.v;\n"
     "if(r%4==3)Object.defineProperty(G.prototype,'v',{get(){return'c'+n},configurable:true});for("
     "let i=0;i<9;i++)add(gv(one))}\n",
     "1244304736"},
    {PRELUDE
     "class A{}class B extends A{}class C extends B{}const o=new C,a=A.prototype,b=B.prototype;\n"
     "function rv(o){return o.v}function cm(o){return o.m()}a.w=0;a.v='a';a.m=()=>'am';\n"
     "for(let i=0;i<9000;i++){rv(o);cm(o)}\n"
     "const say=()=>{add(rv(o));try{add(cm(o))}catch(e){add(e.message)}};\n"
     "for(let r=0;r<40;r++){say();a.v=r;a.m=()=>'n'+r;say();b.v='b'+r;b.m=()=>'bm';say();delete "
     "b.v;delete b.m;say();\n"
     "Object.defineProperty(a,'v',{get(){return'g'+r},configurable:true});say();delete a.v;delete "
     "a.m;say();\n"
     "a.v={toString(){return'o'+r}};a.m=function(){return "
     "this===o};say();Object.setPrototypeOf(b,{v:1,m(){return'x'}});say();\n"
     "Object.setPrototypeOf(b,a);for(let i=0;i<9;i++)say()}\n",
     "163445588"},
    {PRELUDE
     "const cell=n=>{return{}};function f0(a,b){try{try{for(let i=0;i<90;i++){const u=cell(i==80?"
     "(({valueOf(){}})%c):i)}}finally{}}catch(e){add(e.name)}\n"
     "try{for(const i of gen(3)){let u=0.5;for(let k=1;k<60;k++)u+=k/3-(k%5)*u*0.01}}catch(e){"
     "add(e.name)}}\n"
     "for(let r=0;r<140;r++)f0(r,r*3)\n",
     "-2131264328"},
    {PRELUDE
     "const sum=s=>{let t=0;for(let i=0;i<s.length;i++)t=(t*31+s.charCodeAt(i))|0;return t};\n"
     "async function z(n){let a=1;for(let k=0;k<20;k++){a+=Math.max(k,1,2,3,4,5,6,7,8,9,1,2,3,4,5,6"
     ",7,8,9,n);a+=sum('longer text '+k)&7;await a}return a}\n"
     "for(let i=0;i<9;i++)z(i).then(add);0\n",
     "142957819"},
    {"let h=0;const f=()=>{let t=0;for(let i=0;i<300;i++)for(let j=0;j<30;j++)t=(t+j)|0;return t};"
     "for(let k=0;k<9;k++)h+=f();",
     "1174500"},
    {"let h=0,s='let t=0;',l='';for(let k=0;k<30;k++){s+=`let v${k}=u;`;"
     "l+=`v${k}=v${(k+1)%30};t+=v${k}[${k&7}];`}"
     "const f=new Function('u','n',s+'for(let i=0;i<n;i++){'+l+'}return t');"
     "const u=new Uint8Array([1,2,3,4,5,6,7,8]);for(let k=0;k<99;k++)h+=f(u,60);",
     "766260"},
    {"const m=[5e-324,1.5e-322,2e-322,1e-310,7,'x','name',{length:3},null,undefined,true,2.5];"
     "const a=v=>v!==null&&typeof v==='object'?1:0,b=v=>v==null?1:0,c=v=>v==='name'?1:0,"
     "d=v=>v!=null&&v.length>2?1:0,e=v=>typeof v==='function'?1:0,f=v=>v?1:0,"
     "g=v=>{for(let i=0;i<2;i++)if(v!=null&&v.at)return 1;return 0},p=v=>v<'y'?1:0,"
     "q=v=>v!=null&&v[1]==='a'?1:0,r=(v,w)=>v===w?1:0;let h=0;"
     "for(let i=0;i<4000;i++)for(let k=i<2000?4:0;k<m.length;k++){const v=m[k];"
     "h+=a(v)+b(v)+c(v)+d(v)+e(v)+f(v)+g(v)+p(v)+q(v)+r(v,m[(k+i)%12])}",
     "83340"},
    {PRELUDE
     "const cell=n=>{let c=n;return{up:()=>++c,get:()=>c,put(v){c=v;return c}}},pair=(p,q)=>({p,q})"
     ",swap=o=>({p:o.q,q:o.p}),both=o=>o.p+o.q;let kept;\n"
     "const a=(n,x)=>{let t=0;for(let i=0;i<n;i++){const u=cell(i==50?x:i);u.up();u.up();t+=u.get()"
     "}return t},\n"
     "b=(n,x)=>{let t=0,p=x,q=1;for(let i=0;i<n;i++){const u=pair(p,q),v=swap(u);p=v.p+i;q=u.p;"
     "t=both(pair(v.q,p))}return t+'|'+p+'|'+q},\n"
     "c=(n,x)=>{let t='';for(let i=0;i<n;i++){const u={x:i,y:{z:x}};u.x=u.y.z;u.y.z=i;if(i==n-2)"
     "kept=u;t=u.x+u.y.z}return t+JSON.stringify(kept)},\n"
     "d=(n,x)=>{for(let i=0;i<n;i++){const u={x:i};x=u.toString===Object.prototype.toString?u.x:x}"
     "return x},\n"
     "e=x=>{const u={x:1,y:x},v=w=>u.y+w;u.y=u.x;return v(x)},\n"
     "f=(n,x)=>{let r=0;try{for(let i=0;i<n;i++){const u=pair(i,i==60?x:2);r=u.p*u.q}}catch(g){"
     "return r+g.name}return r};\n"
     "const odd=[1.5,'s',null,undefined,2147483647,-0,{valueOf(){return 3}},{valueOf(){throw new "
     "TypeError}},7n,true];\n"
     "for(let r=0;r<200;r++){const x=r<120?r:odd[r%odd.length];for(const g of[()=>a(70,x),()=>b(40"
     ",x),()=>c(30,x),()=>d(30,x),()=>e(x),()=>f(70,x)])try{add(String(g()))}catch(z){add(z.name)}}"
     "\n",
     "1093241203"},
    {PRELUDE "const cell=n=>{let c=n;return{up:()=>++c,get:()=>c}};const "
             "f=(i,v)=>{let u;return[(u={x:i}).x,u.x+1,u.x+v,u.x]},\n"
             "g=(i,v)=>{let u;return{a:(u={x:i}).x,b:u.x+1,c:u.x*v,d:u.x}},"
             "k=(i,v)=>{let u;return[0,(u=cell(i)).up(),[u.up()],u.get()*v,u.get()]};\n"
             "for(let i=0;i<4000;i++){f(i,1);g(i,1);k(i,1)}\n"
             "for(const v of['s',1.5,'3',null,{valueOf(){return 2}}])for(const q of[f,g,k])"
             "add(JSON.stringify(q(1,v)))\n",
     "-2063493922"},
    {"let h=0;const f=a=>{let n=a;const f=()=>()=>n++;const g=f();g();g();return n},"
     "k=(a,v)=>{const u={x:a,y:{z:a}};const w=u.x+u.y.z;return w*v+u.y.z};"
     "for(let i=0;i<30000;i++)h=(h*3+f(i)+k(i,i&1?1.5:'2'))|0",
     "-1946316176"},
    {"let h=0;const S={c:x=>{if(++h>50)throw 0;return x}},U=function(){},q=x=>x;function Z(){let "
     "e=7,f=2;for(;;){(q+q(((e<5)+S.c(((((f)|0)*3-(U[0]&5))&3)))))}}try{Z()}catch{}",
     "51"},
    {PRELUDE "let kept,f;const R=[],mk=(x,y)=>kept=()=>y;\n"
             "function g(){f=()=>R[1];let k=0,s=0;"
             "do{s+=({x:mk(f(),({p:{q:1}}).p)}).x().q}while(++k<1);return s}\n"
             "for(let i=0;i<3000;i++)h+=g();\n",
     "3000"},
    {PRELUDE "const R=[];for(let i=0;i<50;i++){let n=i;R.push(()=>n++)}\n"
             "const a=i=>{let x=i;const g=()=>x;x+=2;const p={f:g,x};x=i*3;return p.f()+p.x},\n"
             "b=i=>{const o={v:i};const g=()=>o.v;o.v++;return g()+o.v},\n"
             "c=i=>{let s=0;for(let j=0;j<3;j++){const g=()=>j+i;s+=g()}return s},\n"
             "d=(i,v)=>{let x=v;const s=()=>{x+=1};const u={s,g:()=>x};u.s();return u.g()};\n"
             "let kept;const e=i=>{let n=i;const g=()=>++n;if(i==2500)kept=g;g();return n};\n"
             "const odd=['s',1.5,null,undefined,-0,2147483647,7n,{valueOf(){return 3}}];\n"
             "for(let i=0;i<3000;i++){h=(h+a(i)*3+b(i)*5+c(i)*7+e(i)+R[i%50]())|0;\n"
             " if(i>2000&&i%97==0){const v=odd[i%8];try{add(d(i,v))}catch(z){add(z.name)}}else "
             "h=(h+d(i,i))|0}\n"
             "add(kept());add(kept())\n",
     "2055751474"},
    {PRELUDE "function f(i){const o={a:i};const g=()=>o.a.b.c;if(i%700==699)o.a=null;\n"
             "if(i%900==899){const t=()=>late;t();let late=1}return i%700==699?g():i}\n"
             "for(let i=0;i<4000;i++)try{h=(h+f(i))|0}catch(x){add(x.stack)}\n",
     "-47414361"},
    {PRELUDE "function* G(n){for(let i=0;i<n;i++){let x=i;const o={g:()=>x,p:{q:i}};x+=o.p.q;\n"
             "yield o.g();x++;yield o.g()+o.p.q}}\n"
             "async function A(n){let t=0;for(let i=0;i<n;i++){let x=i;const g=()=>x,u={g};\n"
             "if(i%64==0)await 0;x+=2;t=(t+u.g())|0}return t}\n"
             "for(let r=0;r<40;r++)for(const v of G(60))h=(h*31+v)|0;\n"
             "A(3000).then(add);0\n",
     "-2098086240"},
};

/**
 * Compiled code reads the caches of a function it has inlined before a loop, also when another one
 * is called there: they stay as long as the code.
 * @return (void)
 */
static void test_inlined_stays(void) {
    if (!jit_threshold)
        return;
    JSRuntime* rt = js_runtime_new();
    JSContext* cx = js_context_new(rt);
    jit_window    = 0;
    jit_threshold = JIT_THRESHOLD;

    Str s = S("var kept=kept||[];kept.push((()=>{const f=new Function('g','o','let t=0;"
              "for(let i=0;i<9;i++)t+=g(o,i&3);return t');(()=>{const g=new Function('o','i',"
              "'return o.a[i]');for(let i=0;i<3000;i++)f(g,{a:[1,2,3,4]})})();return f})());"
              "kept[kept.length-1]");
    const JitCode* code = NULL;
    for (int i = 0; i < 20 && !(code && code->ncodes == 2); i++) {
        JSValue v = js_eval(cx, s, S("t.js"), 1, 0);
        CHECK(v != JS_EXCEPTION);
        code = v == JS_EXCEPTION ? NULL : as_fn(v)->code->jit;
    }
    CHECK(code && code->ncodes == 2);
    js_gc(rt);
    CHECK(code && code->ncodes == 2 && gc_is_marked(rt, code->codes[1]));
    js_context_free(cx);
    js_runtime_free(rt);
}

/**
 * Run the known programs with everything interpreted, with everything compiled at once, and with
 * compilation in between; and with the interrupt function asked at every turn.
 * @return (int)
 */
int main(void) {
    for (size_t i = 0; i < ARRAY_LEN(programs); i++)
        for (size_t k = 0; k < ARRAY_LEN(thresholds); k++) {
            Arena a = {0};
            setenv("JS_GC_STRESS", k == 1 || k == 2 ? "101" : "0", 1);
            CHECK_STR(answer(str_c(programs[i].source), (Run){.threshold = thresholds[k]}, &a),
                      str_c(programs[i].want));
            arena_free(&a);
        }
    setenv("JS_GC_STRESS", "1", 1);
    for (int threshold = 0; threshold < 2; threshold++) {
        Arena a = {0};
        CHECK_STR(answer(S("let h=0;const f=b=>({...b,z:1}),c=[{b:2},[1,2],null];"
                           "for(let i=0;i<300;i++)for(const x of c)h+=f(x).z;"),
                         (Run){.threshold = threshold}, &a),
                  S("900"));
        arena_free(&a);
    }
    setenv("JS_GC_STRESS", "0", 1);
    for (size_t i = 0; i < ARRAY_LEN(programs); i++) {
        Arena a = {0};
        Run run = {.threshold = 1, .poll = true, .collect = 3, .limit = 30000};
        CHECK_STR(answer(str_c(programs[i].source), run, &a), str_c(programs[i].want));
        arena_free(&a);
    }
    test_inlined_stays();
    Arena a = {0};
    f64 t   = now_ms();
    Run run = {.threshold = 1, .limit = 200};
    CHECK(!answer(S("function f(n){let t=0;for(let i=0;i<n;i++)for(let j=0;j<n;j++)for(let k=0;k<n;"
                    "k++)for(let q=0;q<n;q++)t=(t+k)|0;return t}f(20);f(4000)"),
                  run, &a)
               .p);
    CHECK(now_ms() - t < 5000);
    arena_free(&a);
    TEST_DONE();
}
