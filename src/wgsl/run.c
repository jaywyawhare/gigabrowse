#include "internal.h"
#include <math.h>

/**
 * Turn a number of script into one of an override's type.
 * @param m (WgslModule*)
 * @param d (const Decl*)
 * @param x (f64)
 * @return (Num*)
 */
static Num* given(WgslModule* m, const Decl* d, f64 x) {
    Num* v        = val_new(m, d->t);
    const bool u  = d->t->kind == TY_U32;
    const f64 low = u ? 0 : INT32_MIN, high = u ? UINT32_MAX : INT32_MAX;
    if (d->t->kind == TY_BOOL) {
        v->i = x != 0;
    } else if (ty_is_int(d->t)) {
        if (!isfinite(x) || trunc(x) < low || trunc(x) > high)
            wgsl_fail(m, d->tok, "the value of this override is out of range");
        v->i = (i64)trunc(x);
    } else {
        *v = val_check(m, d->t, (Num){.f = x}, d->tok);
    }
    return v;
}

/**
 * Give all overrides their values.
 * @param m (WgslModule*)
 * @param in (const WgslEmitIn*)
 * @param entry (const WgslEntry*)
 * @return (void)
 */
static void settle_overrides(WgslModule* m, const WgslEmitIn* in, const WgslEntry* entry) {
    const size_t n  = m->override_decls.n;
    const Num** all = arena_array(&m->mem, const Num*, n + 1);
    m->late_values  = all;
    for (size_t i = 0; i < n; i++) {
        const Decl* d = m->override_decls.p[i];
        bool used     = false;
        for (size_t k = 0; k < in->nconstants; k++)
            if (in->constants[k].override == i)
                all[i] = given(m, d, in->constants[k].value);
        for (size_t k = 0; k < entry->overrides.n; k++)
            used |= entry->overrides.p[k] == i;
        if (!all[i] && d->init && used)
            all[i] = ex_late(m, d->init);
        if (!all[i] && used)
            wgsl_fail(m, d->tok, "the override '" STR_FMT "' has no value",
                      STR_ARG(str_cut(d->name, 60)));
    }
}

/**
 * Work out the size of the workgroups.
 * @param m (WgslModule*)
 * @param in (const WgslEmitIn*)
 * @param out (WgslEmitOut*)
 * @return (void)
 */
static void workgroup(WgslModule* m, const WgslEmitIn* in, WgslEmitOut* out) {
    u64 all = 1;
    for (int i = 0; i < 3; i++) {
        Expr* w      = m->fn->attrs->workgroup[i];
        const Num* v = w ? ex_late(m, w) : NULL;
        const i64 n  = v ? v->i : 1;
        if (n < 1 || n > in->max_size[i])
            wgsl_fail(m, m->fn->tok, "this size of a workgroup is not possible");
        out->workgroup[i] = (u32)n;
        all *= (u64)n;
    }
    if (all > in->max_invocations)
        wgsl_fail(m, m->fn->tok, "this workgroup is too large");
}

/**
 * Check that the memory of a workgroup is not larger than the limit.
 * @param m (WgslModule*)
 * @param in (const WgslEmitIn*)
 * @return (void)
 */
static void shared_fits(WgslModule* m, const WgslEmitIn* in) {
    u64 bytes = 0;
    bool any  = false;
    for (size_t i = 0; i < m->vars.n; i++) {
        const Decl* d = m->vars.p[i];
        if (d->space != SP_WORKGROUP || d->kind != D_VAR)
            continue;
        const Type* t = d->t;
        any           = true;
        bytes += ((t->late ? t->size * wgsl_count(m, t) : t->size) + 15) & ~(u64)15;
    }
    if (any && bytes > in->max_storage)
        wgsl_fail(m, m->fn->tok, "too much memory for one workgroup");
}

/**
 * Return how many elements an array has, now that the overrides have their values.
 * @param m (WgslModule*)
 * @param t (const Type*)
 * @return (u32)
 */
u32 wgsl_count(WgslModule* m, const Type* t) {
    if (!t->late)
        return t->count;
    const Num* v   = ex_late(m, t->late);
    const u64 size = t->size ? t->size : 1;
    if (!v || v->i < 1 || (u64)v->i > UINT32_MAX / size)
        wgsl_fail(m, t->late->tok, "the length of this array is not possible");
    return (u32)v->i;
}

/**
 * Give one entry point its values and what it needs, and have it written: the module itself stays
 * as it is.
 * @param from (const WgslModule*)
 * @param entry (const WgslEntry*)
 * @param in (const WgslEmitIn*)
 * @param out (WgslEmitOut*)
 * @param write (WgslWrite*)
 * @param ud (void*) for write
 * @param log (Buf*)
 * @return (bool)
 */
bool wgsl_run(const WgslModule* from, const WgslEntry* entry, const WgslEmitIn* in,
              WgslEmitOut* out, WgslWrite* write, void* ud, Buf* log) {
    WgslModule* m = xcalloc(1, sizeof *m);
    *m            = *from;
    m->mem        = (Arena){0};
    m->types.p    = xmalloc(from->types.cap * sizeof *m->types.p);
    memcpy(m->types.p, from->types.p, from->types.n * sizeof *m->types.p);
    m->fns = m->vars = m->bound = (Decls){0};
    m->ios                      = (Ios){0};
    m->work                     = 0;
    m->depth                    = 0;
    m->fn                       = from->entry_decls.p[entry - from->entries.p];
    if (!setjmp(m->out)) {
        settle_overrides(m, in, entry);
        *out = (WgslEmitOut){0};
        if (entry->stage == WGSL_COMPUTE)
            workgroup(m, in, out);
        rf_ios(m, m->fn, &m->ios);
        rf_closure(m->fn, &m->fns, &m->vars);
        shared_fits(m, in);
        write(m, entry, ud);
    } else {
        buf_printf(log, "%u:%u: " STR_FMT, m->error.line, m->error.column, STR_ARG(m->error.text));
    }
    const bool ok = !m->failed;
    vec_free(&m->types);
    vec_free(&m->fns);
    vec_free(&m->vars);
    vec_free(&m->ios);
    arena_free(&m->mem);
    free(m);
    return ok;
}
