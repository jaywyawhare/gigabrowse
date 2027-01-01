#include "emit.h"
#include <stdio.h>

const char wgsl_prelude[] =
    "#include <metal_stdlib>\nusing namespace metal;\n"
    "template<typename T,uint N>struct A{T e[N];};\n"
    "inline int w_safe(int a,int b){return b==0||(a==INT_MIN&&b==-1)?1:b;}\n"
    "inline uint w_safe(uint a,uint b){return b==0u?1u:b;}\n"
    "template<int N>inline vec<int,N> w_safe(vec<int,N> a,vec<int,N> b)"
    "{return select(b,vec<int,N>(1),(b==vec<int,N>(0))||((a==vec<int,N>(INT_MIN))"
    "&&(b==vec<int,N>(-1))));}\n"
    "template<int N>inline vec<uint,N> w_safe(vec<uint,N> a,vec<uint,N> b)"
    "{return select(b,vec<uint,N>(1),b==vec<uint,N>(0));}\n"
    "template<typename T>inline T w_div(T a,T b){return a/w_safe(a,b);}\n"
    "template<typename T>inline T w_mod(T a,T b){return a%w_safe(a,b);}\n"
    "inline int w_toi(float x){return int(clamp(x,-2147483648.0f,2147483520.0f));}\n"
    "inline uint w_tou(float x){return uint(clamp(x,0.0f,4294967040.0f));}\n"
    "template<int N>inline vec<int,N> w_toi(vec<float,N> x)"
    "{return vec<int,N>(clamp(x,-2147483648.0f,2147483520.0f));}\n"
    "template<int N>inline vec<uint,N> w_tou(vec<float,N> x)"
    "{return vec<uint,N>(clamp(x,0.0f,4294967040.0f));}\n"
    "template<typename T>inline T w_abs(T x){return abs(x);}\n"
    "inline uint w_abs(uint x){return x;}\n"
    "template<int N>inline vec<uint,N> w_abs(vec<uint,N> x){return x;}\n"
    "template<typename T>inline T w_sign(T x){return sign(x);}\n"
    "inline int w_sign(int x){return int(x>0)-int(x<0);}\n"
    "template<int N>inline vec<int,N> w_sign(vec<int,N> x)"
    "{return vec<int,N>(x>0)-vec<int,N>(x<0);}\n"
    "template<typename T>inline T w_clamp(T x,T a,T b){return min(max(x,a),b);}\n"
    "template<typename T,int N>inline T w_dot(vec<T,N> a,vec<T,N> b){return dot(a,b);}\n"
    "template<int N>inline uint w_dot(vec<uint,N> a,vec<uint,N> b)"
    "{uint s=0;for(int i=0;i<N;i++)s+=a[i]*b[i];return s;}\n"
    "template<int N>inline int w_dot(vec<int,N> a,vec<int,N> b)"
    "{return as_type<int>(w_dot(as_type<vec<uint,N>>(a),as_type<vec<uint,N>>(b)));}\n"
    "inline float w_length(float x){return abs(x);}\n"
    "template<typename T,int N>inline T w_length(vec<T,N> x){return length(x);}\n"
    "template<typename T>inline auto w_distance(T a,T b){return w_length(a-b);}\n"
    "template<typename T>inline T w_smoothstep(T a,T b,T x)"
    "{T t=saturate((x-a)/(b-a));return t*t*(T(3)-T(2)*t);}\n"
    "template<typename T,int N>inline vec<T,N> w_mix(vec<T,N> a,vec<T,N> b,T k)"
    "{return mix(a,b,vec<T,N>(k));}\n"
    "template<typename T>inline T w_degrees(T x){return x*T(57.295779513f);}\n"
    "template<typename T>inline T w_radians(T x){return x*T(0.017453292519f);}\n"
    "template<typename T>inline T w_tanh(T x){return tanh(clamp(x,T(-20),T(20)));}\n"
    "template<typename T>inline T w_extract(T x,uint o,uint n)"
    "{o=min(o,32u);n=min(n,32u-o);return n==0u?T(0):extract_bits(x,o,n);}\n"
    "template<typename T>inline T w_insert(T x,T y,uint o,uint n)"
    "{o=min(o,32u);n=min(n,32u-o);return n==0u?x:insert_bits(x,y,o,n);}\n"
    "template<typename T>inline T w_first_trailing(T x)"
    "{return select(ctz(x),T(-1),x==T(0));}\n"
    "inline uint w_first_leading(uint x){return 31u-clz(x);}\n"
    "inline int w_first_leading(int x){return 31-clz(x<0?~x:x);}\n"
    "template<int N>inline vec<uint,N> w_first_leading(vec<uint,N> x){return 31u-clz(x);}\n"
    "template<int N>inline vec<int,N> w_first_leading(vec<int,N> x)"
    "{return 31-clz(select(x,~x,x<0));}\n"
    "inline float w_quantize(float x){return float(half(x));}\n"
    "template<int N>inline vec<float,N> w_quantize(vec<float,N> x)"
    "{return vec<float,N>(vec<half,N>(x));}\n"
    "inline uint w_pack2h(float2 v){return as_type<uint>(half2(v));}\n"
    "inline float2 w_unpack2h(uint x){return float2(as_type<half2>(x));}\n"
    "inline uint w_pack4u(uint4 v)"
    "{v&=255u;return v.x|v.y<<8|v.z<<16|v.w<<24;}\n"
    "inline uint w_pack4uc(uint4 v){return w_pack4u(min(v,255u));}\n"
    "inline uint w_pack4i(int4 v){return w_pack4u(as_type<uint4>(v));}\n"
    "inline uint w_pack4ic(int4 v){return w_pack4i(clamp(v,-128,127));}\n"
    "inline uint4 w_unpack4u(uint x){return uint4(x,x>>8,x>>16,x>>24)&255u;}\n"
    "inline int4 w_unpack4i(uint x){return as_type<int4>(uint4(x<<24,x<<16,x<<8,x))>>24;}\n"
    "inline int w_dot4i(uint a,uint b){return w_dot(w_unpack4i(a),w_unpack4i(b));}\n"
    "inline uint w_dot4u(uint a,uint b){return w_dot(w_unpack4u(a),w_unpack4u(b));}\n"
    "inline uint w_layer(int i,uint n){return uint(clamp(i,0,int(n)-1));}\n"
    "inline uint w_layer(uint i,uint n){return min(i,n-1u);}\n"
    "template<typename X>inline auto w_load1(X t,uint p,uint l)"
    "{return l==0u&&p<t.get_width()?t.read(p):decltype(t.read(p))(0);}\n"
    "template<typename X>inline auto w_load2(X t,uint2 p,uint l)"
    "{return l<t.get_num_mip_levels()&&all(p<uint2(t.get_width(l),t.get_height(l)))"
    "?t.read(p,l):decltype(t.read(p,l))(0);}\n"
    "template<typename X>inline auto w_load2a(X t,uint2 p,uint a,uint l)"
    "{return l<t.get_num_mip_levels()&&a<t.get_array_size()"
    "&&all(p<uint2(t.get_width(l),t.get_height(l)))?t.read(p,a,l):decltype(t.read(p,a,l))(0);}\n"
    "template<typename X>inline auto w_load3(X t,uint3 p,uint l)"
    "{return l<t.get_num_mip_levels()&&all(p<uint3(t.get_width(l),t.get_height(l),"
    "t.get_depth(l)))?t.read(p,l):decltype(t.read(p,l))(0);}\n"
    "template<typename X>inline auto w_loadm(X t,uint2 p,uint s)"
    "{return s<t.get_num_samples()&&all(p<uint2(t.get_width(),t.get_height()))"
    "?t.read(p,s):decltype(t.read(p,s))(0);}\n"
    "template<typename X>inline bool w_in(X t,uint p){return p<t.get_width();}\n"
    "template<typename X>inline bool w_in(X t,uint2 p)"
    "{return all(p<uint2(t.get_width(),t.get_height()));}\n"
    "template<typename X>inline bool w_in(X t,uint3 p)"
    "{return all(p<uint3(t.get_width(),t.get_height(),t.get_depth()));}\n"
    "template<typename X>inline bool w_ina(X t,uint2 p,uint a)"
    "{return w_in(t,p)&&a<t.get_array_size();}\n"
    "template<typename X>inline float2 w_edge(X t,float2 p)"
    "{float2 h=0.5f/float2(t.get_width(),t.get_height());return clamp(p,h,1.0f-h);}\n"
    "inline uint4 w_raw(device const uchar* p,uint z,uint at,uint bytes,uint n)"
    "{uint4 r=0;if(at>z||n*bytes>z-at)return r;for(uint i=0;i<n;i++)"
    "r[i]=bytes==1u?uint(p[at+i]):bytes==2u?uint(((device const ushort*)(p+at))[i])"
    ":((device const uint*)(p+at))[i];return r;}\n";

const char wgsl_prelude_half[] = "inline half w_length(half x){return abs(x);}\n";

/**
 * Tell whether a vector takes less room in a struct or behind a pointer than as a value: three
 * numbers, which Metal else gives the room of four.
 * @param t (const Type*)
 * @return (bool)
 */
bool em_packs(const Type* t) { return t->kind == TY_VEC && t->n == 3 && t->of->kind != TY_BOOL; }

/**
 * Write the struct of a type, and those it needs, if they are not there yet.
 * @param e (Emit*)
 * @param t (const Type*)
 * @return (void)
 */
static void define(Emit* e, const Type* t) {
    const Struct* s = t->s;
    Buf b           = {0};
    u64 at          = 0;
    for (size_t i = 0; i < e->structs.n; i++)
        if (e->structs.p[i] == s)
            return;
    vec_push(&e->structs, s);
    buf_printf(&b, "struct S%u{", s->id);
    for (u32 i = 0; i < s->n; i++) {
        const Member* x = &s->m[i];
        if (!t->has_bool && x->offset > at)
            buf_printf(&b, "char p%u[%u];", i, (u32)(x->offset - at));
        em_member(e, &b, x->t);
        buf_printf(&b, " m%u%s;", i, x->t->endless ? "[1]" : "");
        at = x->offset + x->t->size;
    }
    if (!t->has_bool && !t->endless && t->size > at)
        buf_printf(&b, "char p%u[%u];", s->n, (u32)(t->size - at));
    buf_puts(&b, S("};\n"));
    if (t->shareable && !t->endless)
        buf_printf(&b, "static_assert(sizeof(S%u)==%llu,\"\");\n", s->id,
                   (unsigned long long)t->size);
    buf_puts(&e->types, buf_str(&b));
    buf_free(&b);
}

/**
 * Write the type of a texture.
 * @param b (Buf*)
 * @param t (const Type*)
 * @return (void)
 */
static void texture_type(Buf* b, const Type* t) {
    static const char* const dims[]   = {"1d", "2d", "2d_array", "cube", "cube_array", "3d"};
    static const char* const access[] = {"", "read", "write", "read_write"};
    const char* of = t->of->kind == TY_I32 ? "int" : t->of->kind == TY_U32 ? "uint" : "float";
    buf_printf(b, "%s%s%s<%s", t->depth ? "depth" : "texture", dims[t->dim],
               t->multisampled ? "_ms" : "", of);
    if (t->multisampled)
        buf_puts(b, S(",access::read"));
    else if (t->kind == TY_STORAGE_TEXTURE)
        buf_printf(b, ",access::%s", access[t->access]);
    buf_putc(b, '>');
}

/**
 * Write a pointer.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param of (const Type*)
 * @param space (Space)
 * @param access (WgslAccess)
 * @return (void)
 */
static void pointer(Emit* e, Buf* b, const Type* of, Space space, WgslAccess access) {
    buf_puts(b, space == SP_WORKGROUP                        ? S("threadgroup ")
                : space == SP_UNIFORM                        ? S("constant ")
                : space == SP_STORAGE && access == WGSL_READ ? S("const device ")
                : space == SP_STORAGE                        ? S("device ")
                                                             : S("thread "));
    if (of->kind == TY_ARRAY && of->endless)
        em_type(e, b, of->of);
    else
        em_member(e, b, of);
    buf_putc(b, '*');
}

/**
 * Write a pointer to a variable of the module.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param d (const Decl*)
 * @return (void)
 */
void em_memory(Emit* e, Buf* b, const Decl* d) {
    pointer(e, b, d->t, (Space)d->space, (WgslAccess)d->access);
}

/**
 * Write a type as values have it.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param t (const Type*)
 * @return (void)
 */
void em_type(Emit* e, Buf* b, const Type* t) {
    static const char* const plain[] = {[TY_VOID] = "void", [TY_BOOL] = "bool", [TY_I32] = "int",
                                        [TY_U32] = "uint",  [TY_F32] = "float", [TY_F16] = "half"};
    switch ((TypeKind)t->kind) {
    case TY_VEC:
        buf_printf(b, "%s%d", plain[t->of->kind], t->n);
        break;
    case TY_MAT:
        buf_printf(b, "%s%dx%d", plain[t->of->kind], t->n, t->rows);
        break;
    case TY_ARRAY:
        buf_puts(b, S("A<"));
        em_type(e, b, t->of);
        buf_printf(b, ",%u>", wgsl_count(e->m, t));
        break;
    case TY_STRUCT:
        define(e, t);
        buf_printf(b, "S%u", t->s->id);
        break;
    case TY_ATOMIC:
        buf_puts(b, t->of->kind == TY_I32 ? S("atomic_int") : S("atomic_uint"));
        break;
    case TY_PTR:
        pointer(e, b, t->of, (Space)t->space, (WgslAccess)t->access);
        break;
    case TY_SAMPLER:
        buf_puts(b, S("sampler"));
        break;
    case TY_TEXTURE:
    case TY_STORAGE_TEXTURE:
    case TY_EXTERNAL:
        texture_type(b, t);
        break;
    default:
        buf_puts(b, str_c(plain[t->kind]));
        break;
    }
}

/**
 * Write a type as a struct or a pointer has it.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param t (const Type*)
 * @return (void)
 */
void em_member(Emit* e, Buf* b, const Type* t) {
    if (em_packs(t))
        buf_puts(b, S("packed_"));
    em_type(e, b, t->endless && t->kind == TY_ARRAY ? t->of : t);
}

/**
 * Write a number.
 * @param b (Buf*)
 * @param t (const Type*)
 * @param x (Num)
 * @return (void)
 */
void em_number(Buf* b, const Type* t, Num x) {
    char text[40];
    switch ((TypeKind)t->kind) {
    case TY_BOOL:
        buf_puts(b, x.i ? S("true") : S("false"));
        return;
    case TY_U32:
        buf_printf(b, "%lluu", (unsigned long long)x.i);
        return;
    case TY_F32:
    case TY_F16:
        snprintf(text, sizeof text, "%.9g", x.f);
        buf_printf(b, "%s%s%s%s", t->kind == TY_F16 ? "half(" : "(", text,
                   strpbrk(text, ".e") ? "f" : ".0f", ")");
        return;
    default:
        if (x.i == INT32_MIN)
            buf_puts(b, S("(-2147483647-1)"));
        else
            buf_printf(b, x.i < 0 ? "(%lld)" : "%lld", (long long)x.i);
        return;
    }
}

static void parts(Emit* e, Buf* b, const Type* t, const Num* v);

/**
 * Write a constant that is part of another, which cannot take it from a table.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param t (const Type*)
 * @param v (const Num*)
 * @return (void)
 */
static void inside(Emit* e, Buf* b, const Type* t, const Num* v) {
    if (t->kind != TY_ARRAY) {
        em_value(e, b, t, v);
        return;
    }
    em_type(e, b, t);
    parts(e, b, t, v);
}

/**
 * Write the parts of a value between braces.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param t (const Type*)
 * @param v (const Num*)
 * @return (void)
 */
static void parts(Emit* e, Buf* b, const Type* t, const Num* v) {
    if (t->kind == TY_ARRAY) {
        const u64 n = ty_leaves(t->of);
        buf_puts(b, S("{{"));
        for (u32 i = 0; i < t->count && b->n < WGSL_MSL_MAX; i++) {
            if (i)
                buf_putc(b, ',');
            inside(e, b, t->of, v + n * i);
        }
        buf_puts(b, S("}}"));
        return;
    }
    u64 at = 0;
    buf_putc(b, '{');
    for (u32 i = 0; i < t->s->n; i++) {
        const Member* x = &t->s->m[i];
        if (!t->has_bool && x->offset > at)
            buf_puts(b, i ? S(",{}") : S("{}"));
        if (i || (!t->has_bool && x->offset > at))
            buf_putc(b, ',');
        if (em_packs(x->t))
            em_member(e, b, x->t);
        buf_putc(b, '(');
        inside(e, b, x->t, v);
        buf_putc(b, ')');
        v += ty_leaves(x->t);
        at = x->offset + x->t->size;
    }
    buf_putc(b, '}');
}

/**
 * Write the name of a table with a constant, which is made if there is none yet.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param t (const Type*)
 * @param v (const Num*)
 * @return (void)
 */
static void table(Emit* e, Buf* b, const Type* t, const Num* v) {
    for (size_t i = 0; i < e->tables.n; i++)
        if (e->tables.p[i].v == v && e->tables.p[i].t == t) {
            buf_printf(b, "k%u", e->tables.p[i].id);
            return;
        }
    Buf text = {0};
    buf_puts(&text, S("constant "));
    em_type(e, &text, t);
    const u32 id = ++e->ids;
    buf_printf(&text, " k%u=", id);
    parts(e, &text, t, v);
    buf_puts(&text, S(";\n"));
    buf_puts(&e->types, buf_str(&text));
    buf_free(&text);
    vec_push(&e->tables, (Table){v, t, id});
    buf_printf(b, "k%u", id);
}

/**
 * Write a constant.
 * @param e (Emit*)
 * @param b (Buf*)
 * @param t (const Type*)
 * @param v (const Num*)
 * @return (void)
 */
void em_value(Emit* e, Buf* b, const Type* t, const Num* v) {
    e->cut |= b->n > WGSL_MSL_MAX || e->types.n > WGSL_MSL_MAX;
    if (e->cut)
        return;
    if (ty_is_scalar(t)) {
        em_number(b, t, *v);
        return;
    }
    if (t->kind == TY_ARRAY) {
        table(e, b, t, v);
        return;
    }
    em_type(e, b, t);
    if (t->kind == TY_STRUCT) {
        parts(e, b, t, v);
        return;
    }
    const Type* part = t->kind == TY_MAT ? ty_vec(e->m, t->of, t->rows) : t->of;
    const u64 n      = ty_leaves(part);
    buf_putc(b, '(');
    for (int i = 0; i < t->n; i++) {
        if (i)
            buf_putc(b, ',');
        em_value(e, b, part, v + n * (u64)i);
    }
    buf_putc(b, ')');
}
