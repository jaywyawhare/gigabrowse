#include "spv.h"

static void statement(Spv* e, const Stmt* s);

/**
 * Write the statements of a block; those behind a jump are left out.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
void spv_block(Spv* e, const Stmt* s) {
    for (const Stmt* i = s->body; i && !e->cut && !e->dead; i = i->next)
        statement(e, i);
}

/**
 * Write a local declaration. A pointer is not a value: what it names is noted.
 * @param e (Spv*)
 * @param d (const Decl*)
 * @return (void)
 */
static void declaration(Spv* e, const Decl* d) {
    if (d->kind == D_CONST)
        return;
    if (d->t->kind == TY_PTR) {
        SpRef* r = arena_new(&e->m->mem, SpRef);
        spv_pointee(e, d->init, r);
        for (u32 i = 0; i < r->n; i++) {
            if (spv_known(e, r->idx[i]))
                continue;
            const u32 var = spv_variable(e, spv_scalar(e, TY_U32));
            spv_code(e, OP_STORE, IDS(var, r->idx[i]));
            r->idx[i] = var | 1u << 31;
        }
        e->locals[d->id].ref = r;
        return;
    }
    const u32 type = spv_type(e, d->t, false);
    const u32 var  = spv_variable(e, type);
    const u32 from = d->init ? spv_expr(e, d->init) : spv_zero(e, type);
    spv_code(e, OP_STORE, IDS(var, from));
    e->locals[d->id].var = var;
}

/**
 * Write an assignment.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
static void assignment(Spv* e, const Stmt* s) {
    if (!s->a) {
        spv_expr(e, s->b);
        return;
    }
    SpRef r;
    spv_ref(e, s->a, &r);
    if (s->op != '=') {
        e->twice     = s->b->a;
        e->twice_ref = &r;
    }
    const u32 value = spv_expr(e, s->b);
    e->twice        = NULL;
    spv_store(e, &r, value);
}

/**
 * Write a step up or down.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
static void step(Spv* e, const Stmt* s) {
    SpRef r;
    spv_ref(e, s->a, &r);
    const bool sign = r.t->kind == TY_I32;
    const u32 type  = spv_type(e, r.t, false);
    const u32 one   = sign ? spv_int(e, 1) : spv_uint(e, 1);
    const u32 was   = spv_load(e, &r);
    const u32 do_   = (char)s->op == '+' ? OP_I_ADD : OP_I_SUB;
    spv_store(e, &r, spv_value(e, do_, type, IDS(was, one)));
}

/**
 * Write an if with all its elses.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
static void branches(Spv* e, const Stmt* s) {
    const u32 end = spv_new(e);
    const u32 yes = spv_new(e), no = s->other ? spv_new(e) : end;
    const u32 c = spv_expr(e, s->a);
    spv_code(e, OP_SELECTION_MERGE, IDS(end, 0));
    spv_code(e, OP_BRANCH_IF, IDS(c, yes, no));
    spv_label(e, yes);
    spv_block(e, s->body);
    spv_branch(e, end);
    if (s->other) {
        spv_label(e, no);
        if (s->other->kind == ST_BLOCK)
            spv_block(e, s->other);
        else
            branches(e, s->other);
        spv_branch(e, end);
    }
    spv_label(e, end);
}

/**
 * Write a switch.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
static void choice(Spv* e, const Stmt* s) {
    const u32 end   = spv_new(e);
    const u32 value = spv_expr(e, s->a);
    Words words     = {0};
    u32 fallback = end, n = 0;
    for (const Stmt* c = s->body; c; c = c->next)
        n++;
    u32* labels = arena_array(&e->m->mem, u32, n + 1);
    vec_push(&words, value);
    vec_push(&words, 0);
    u32 i = 0;
    for (const Stmt* c = s->body; c; c = c->next, i++) {
        labels[i] = spv_new(e);
        for (u32 k = 0; k < c->nsel; k++) {
            vec_push(&words, (u32)c->sel[k]->v[0].i);
            vec_push(&words, labels[i]);
        }
        if (c->is_default)
            fallback = labels[i];
    }
    words.p[1]    = fallback;
    const u32 out = e->brk;
    e->brk        = end;
    spv_code(e, OP_SELECTION_MERGE, IDS(end, 0));
    spv_code(e, OP_SWITCH, words.p, words.n);
    vec_free(&words);
    i = 0;
    for (const Stmt* c = s->body; c; c = c->next, i++) {
        spv_label(e, labels[i]);
        spv_block(e, c->body);
        spv_branch(e, end);
    }
    e->brk = out;
    spv_label(e, end);
}

/**
 * Write what a loop asks before each turn; one that may not end gets only so many turns.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @param body (u32) label
 * @param end (u32) label
 * @return (void)
 */
static void loop_condition(Spv* e, const Stmt* s, u32 body, u32 end) {
    const u32 truth = spv_scalar(e, TY_BOOL), u = spv_scalar(e, TY_U32);
    u32 go = s->a ? spv_expr(e, s->a) : 0;
    if (!s->counted) {
        if (go) {
            const u32 more = spv_new(e), on = spv_new(e);
            spv_code(e, OP_SELECTION_MERGE, IDS(on, 0));
            spv_code(e, OP_BRANCH_IF, IDS(go, more, on));
            spv_label(e, on);
            spv_code(e, OP_BRANCH, IDS(end));
            spv_label(e, more);
        }
        const u32 was = spv_value(e, OP_LOAD, u, IDS(e->turns));
        const u32 now = spv_value(e, OP_I_ADD, u, IDS(was, spv_uint(e, 1)));
        spv_code(e, OP_STORE, IDS(e->turns, now));
        go = spv_value(e, OP_U_LESS, truth, IDS(now, spv_uint(e, SPV_TURNS)));
    }
    if (go)
        spv_code(e, OP_BRANCH_IF, IDS(go, body, end));
    else
        spv_code(e, OP_BRANCH, IDS(body));
}

/**
 * Write what a loop does between two turns.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @param head (u32) label
 * @param end (u32) label
 * @return (void)
 */
static void loop_step(Spv* e, const Stmt* s, u32 head, u32 end) {
    u32 leave = 0;
    if (s->kind == ST_FOR && s->step)
        statement(e, s->step);
    for (const Stmt* i = s->kind == ST_LOOP && s->step ? s->step->body : NULL; i; i = i->next) {
        if (i->kind == ST_BREAK_IF)
            leave = spv_expr(e, i->a);
        else
            statement(e, i);
    }
    if (leave)
        spv_code(e, OP_BRANCH_IF, IDS(leave, end, head));
    else
        spv_code(e, OP_BRANCH, IDS(head));
    e->dead = true;
}

/**
 * Write a loop.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
static void loop(Spv* e, const Stmt* s) {
    if (s->init)
        statement(e, s->init);
    const u32 head = spv_new(e), test = spv_new(e), body = spv_new(e), next = spv_new(e),
              end = spv_new(e);
    const u32 out = e->brk, on = e->cont;
    spv_branch(e, head);
    spv_label(e, head);
    spv_code(e, OP_LOOP_MERGE, IDS(end, next, 0));
    spv_branch(e, test);
    spv_label(e, test);
    loop_condition(e, s, body, end);
    e->brk  = end;
    e->cont = next;
    spv_label(e, body);
    spv_block(e, s->body);
    spv_branch(e, next);
    spv_label(e, next);
    loop_step(e, s, head, end);
    e->brk  = out;
    e->cont = on;
    spv_label(e, end);
}

/**
 * Write a return.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
static void give_back(Spv* e, const Stmt* s) {
    if (s->a) {
        const u32 value = spv_expr(e, s->a);
        spv_code(e, OP_RETURN_VALUE, IDS(value));
    } else {
        spv_code(e, OP_RETURN, NULL, 0);
    }
    e->dead = true;
}

/**
 * Write a statement.
 * @param e (Spv*)
 * @param s (const Stmt*)
 * @return (void)
 */
static void statement(Spv* e, const Stmt* s) {
    switch ((StmtKind)s->kind) {
    case ST_BLOCK:
        spv_block(e, s);
        break;
    case ST_DECL:
        declaration(e, s->d);
        break;
    case ST_ASSIGN:
        assignment(e, s);
        break;
    case ST_STEP:
        step(e, s);
        break;
    case ST_CALL:
        spv_call(e, s->a);
        break;
    case ST_IF:
        branches(e, s);
        break;
    case ST_SWITCH:
        choice(e, s);
        break;
    case ST_LOOP:
    case ST_WHILE:
    case ST_FOR:
        loop(e, s);
        break;
    case ST_BREAK:
        spv_branch(e, e->brk);
        break;
    case ST_CONTINUE:
        spv_branch(e, e->cont);
        break;
    case ST_RETURN:
        give_back(e, s);
        break;
    case ST_DISCARD:
        spv_cap(e, CAP_DEMOTE);
        spv_code(e, OP_DEMOTE, NULL, 0);
        break;
    default:
        break;
    }
}

/**
 * Return the number of the function for a declaration and what its pointers point to; one that is
 * not written yet is put in line.
 * @param e (Spv*)
 * @param d (const Decl*)
 * @param params (SpParam*) one for each parameter, kept
 * @return (u32)
 */
u32 spv_function(Spv* e, const Decl* d, SpParam* params) {
    for (size_t i = 0; i < e->made.n; i++)
        if (e->made.p[i].d == d &&
            !memcmp(e->made.p[i].params, params, d->nparams * sizeof *params))
            return e->made.p[i].id;
    if (e->made.n >= SPV_INSTANCES)
        wgsl_fail(e->m, d->tok, "this shader passes too many different pointers");
    SpParam* kept = arena_array(&e->m->mem, SpParam, d->nparams + 1);
    memcpy(kept, params, d->nparams * sizeof *params);
    const u32 id = spv_new(e);
    vec_push(&e->made, (SpFunction){d, id, kept});
    return id;
}

/**
 * Give one parameter its place in the function that is being written.
 * @param e (Spv*)
 * @param p (const Decl*)
 * @param shape (const SpParam*)
 * @param types (Words*) gets the types of what the function takes
 * @param head (Words*) gets the instructions that take it
 * @return (void)
 */
static void parameter(Spv* e, const Decl* p, const SpParam* shape, Words* types, Words* head) {
    const Type* t = p->t;
    SpLocal* l    = &e->locals[p->id];
    if (t->kind == TY_SAMPLER || t->kind == TY_TEXTURE || t->kind == TY_STORAGE_TEXTURE) {
        l->var = shape->base;
        return;
    }
    if (t->kind != TY_PTR) {
        const u32 type = spv_type(e, t, false), value = spv_new(e);
        vec_push(types, type);
        spv_put(head, OP_FUNCTION_PARAMETER, IDS(type, value));
        l->var = spv_variable(e, type);
        spv_code(e, OP_STORE, IDS(l->var, value));
        return;
    }
    SpRef* r = arena_new(&e->m->mem, SpRef);
    *r       = (SpRef){.base    = shape->base,
                       .sc      = shape->sc,
                       .laid    = shape->laid,
                       .wrapped = shape->wrapped,
                       .root    = shape->root,
                       .t       = t->of,
                       .n       = shape->n};
    if (shape->local) {
        const u32 type = spv_pointer(e, SC_FUNCTION, spv_type(e, shape->root, false));
        r->base        = spv_new(e);
        vec_push(types, type);
        spv_put(head, OP_FUNCTION_PARAMETER, IDS(type, r->base));
    }
    for (u32 i = 0; i < shape->n; i++) {
        r->idx[i] = shape->idx[i];
        if (r->idx[i])
            continue;
        const u32 type = spv_scalar(e, TY_U32), value = spv_new(e), var = spv_variable(e, type);
        vec_push(types, type);
        spv_put(head, OP_FUNCTION_PARAMETER, IDS(type, value));
        spv_code(e, OP_STORE, IDS(var, value));
        r->idx[i] = var | 1u << 31;
    }
    l->ref = r;
}

/**
 * Write one function of the shader.
 * @param e (Spv*)
 * @param f (const SpFunction*)
 * @return (void)
 */
void spv_write_function(Spv* e, const SpFunction* f) {
    const Decl* d    = f->d;
    const u32 id     = f->id;
    SpParam* shapes  = f->params;
    const u32 result = d->gives ? spv_type(e, d->gives, false) : spv_scalar(e, TY_VOID);
    Words types = {0}, head = {0};
    vec_push(&types, result);
    memset(e->locals, 0, ((size_t)e->m->ids + 1) * sizeof *e->locals);
    e->vars.n = e->body.n = 0;
    e->dead               = false;
    for (u32 i = 0; i < d->nparams; i++)
        parameter(e, d->params[i], &shapes[i], &types, &head);
    spv_block(e, d->body);
    if (!e->dead && d->gives) {
        const u32 nothing = spv_zero(e, result);
        spv_code(e, OP_RETURN_VALUE, IDS(nothing));
    } else if (!e->dead) {
        spv_code(e, OP_RETURN, NULL, 0);
    }
    const u32 type  = spv_global(e, OP_TYPE_FUNCTION, types.p, types.n);
    const u32 label = spv_new(e);
    spv_put(&e->funcs, OP_FUNCTION, IDS(result, id, 0, type));
    for (size_t i = 0; i < head.n; i++)
        vec_push(&e->funcs, head.p[i]);
    spv_put(&e->funcs, OP_LABEL, IDS(label));
    for (size_t i = 0; i < e->vars.n; i++)
        vec_push(&e->funcs, e->vars.p[i]);
    for (size_t i = 0; i < e->body.n; i++)
        vec_push(&e->funcs, e->body.p[i]);
    spv_put(&e->funcs, OP_FUNCTION_END, NULL, 0);
    vec_free(&types);
    vec_free(&head);
}
