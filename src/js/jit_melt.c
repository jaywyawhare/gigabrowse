#include "jit_flow.h"

enum {
    MAX_THINGS  = 12,
    MAX_SLOTS   = 8,
    MAX_STRETCH = 800,
    MAX_TRIES   = 8,
    MAX_WORK    = 60000,
};

typedef u8 Content;

typedef struct Place {
    PropKey key;
    u8 reg;
    bool set;
    Content has;
} Place;

typedef struct Thing {
    u8 op;
    u32 pc;
    const FnCode* code;
    Place outer;
    Place slots[MAX_SLOTS];
    u32 n;
} Thing;

typedef struct Melt {
    JitFlow* f;
    const JitFlow* plain;
    VEC(u16) out;
    VEC(JitOrigin) origin;
    u32* moved;
    VEC(u32) jumps;
    VEC(u32) fallbacks;
    u32 nregs, work;
    Content in[JIT_MAX_REGS + 1];
    u8 at[JIT_MAX_REGS + 1];
    Thing things[MAX_THINGS];
    u32 nthings, next_reg, start;
    u32 made[MAX_THINGS];
    u32 nmade;
    const u64* needed;
    bool changed;
} Melt;

typedef enum { GO_ON, GIVE_UP, TRY_AGAIN } Outcome;

/**
 * Append an instruction.
 * @param m (Melt*)
 * @param from (JitOrigin)
 * @param units (const u16*)
 * @param n (u32)
 * @return (void)
 */
static void put(Melt* m, JitOrigin from, const u16* units, u32 n) {
    for (u32 k = 0; k < n; k++) {
        vec_push(&m->out, units[k]);
        vec_push(&m->origin, from);
    }
}

/**
 * Note that a thing has to be made after all.
 * @param m (Melt*)
 * @param c (Content)
 * @return (Outcome)
 */
static Outcome keep(Melt* m, Content c) {
    if (m->nmade == MAX_THINGS)
        return GIVE_UP;
    m->made[m->nmade++] = m->things[c - 1].pc;
    return TRY_AGAIN;
}

/**
 * Take registers that nothing else uses.
 * @param m (Melt*)
 * @param n (u32) how many neighbours
 * @return (u32)
 */
static u32 take_regs(Melt* m, u32 n) {
    u32 r = m->next_reg;
    if (r + n > JIT_MAX_REGS)
        return 0;
    m->next_reg += n;
    return r;
}

/**
 * Tell whether `slow` reads a register.
 * @param m (const Melt*)
 * @param r (u32)
 * @return (bool)
 */
static bool is_needed(const Melt* m, u32 r) { return r < m->plain->nregs && reg_in(m->needed, r); }

/**
 * Choose where registers go that an instruction writes.
 * @param m (Melt*)
 * @param r (u32)
 * @param n (u32) how many neighbours, 1 or 2
 * @return (bool) false when there are no registers left
 */
static bool write_regs(Melt* m, u32 r, u32 n) {
    u32 to = r;
    if ((is_needed(m, r) || is_needed(m, r + n - 1)) && !(to = take_regs(m, n)))
        return false;
    for (u32 k = 0; k < n; k++) {
        m->at[r + k] = (u8)(to + k);
        m->in[r + k] = 0;
    }
    return true;
}

/**
 * Tell whether an instruction adds to an array that was begun before the stretch.
 * @param m (const Melt*)
 * @param op (u8)
 * @param r (u32) the array
 * @return (bool)
 */
static bool adds_to_older(const Melt* m, u8 op, u32 r) {
    return op == OP_ARRPUSH && is_needed(m, r) && m->at[r] == r;
}

/**
 * Append an instruction to the stretch unless something in it makes that impossible; what it reads
 * are values.
 * @param m (Melt*)
 * @param i (JitIns) with the code whose constants it uses
 * @param units (const u16*) of which the registers are still those of the function
 * @return (Outcome)
 */
static Outcome put_real(Melt* m, JitIns i, const u16* units) {
    JitOrigin from = m->f->origin ? m->f->origin[i.pc] : (JitOrigin){.pc = i.pc};
    JitIns fresh = {.p = units, .c = i.c, .pc = i.pc, .op = (u8)units[0], .x = (u8)(units[0] >> 8)};
    u16 moved[8];
    JitRegs r;
    fresh.len  = jit_ins_len[fresh.op];
    from.cold  = false;
    u32 effect = jinline_effect(fresh), n = 0;
    jflow_regs(fresh, &r);
    if (adds_to_older(m, fresh.op, units[1]))
        effect |= JE_STORES;
    if (effect == JE_NEVER || r.nrange || (effect & JE_GIVES_UP && m->changed))
        return GIVE_UP;
    if (effect & JE_STORES)
        m->changed = true;
    for (const char* f = jit_formats[fresh.op]; *f; f++) {
        if (*f == 'x')
            continue;
        n++;
        moved[n] = *f == 'r' && units[n] != 0xFFFF ? m->at[units[n]] : units[n];
        if (*f == 'j')
            moved[++n] = 0;
    }
    if (r.nwrites) {
        if (!write_regs(m, units[1], r.nwrites))
            return GIVE_UP;
        moved[1] = m->at[units[1]];
    }
    moved[0] = units[0];
    put(m, from, moved, fresh.len);
    return GO_ON;
}

/**
 * Append a MOVE.
 * @param m (Melt*)
 * @param i (JitIns) the instruction it stands for
 * @param to (u32)
 * @param from (u32)
 * @return (Outcome)
 */
static Outcome put_move(Melt* m, JitIns i, u32 to, u32 from) {
    return put_real(m, i, (u16[]){OP_MOVE, (u16)to, (u16)from});
}

/**
 * Put what is in a register into a property or variable.
 * @param m (Melt*)
 * @param i (JitIns)
 * @param p (Place*)
 * @param r (u32)
 * @return (Outcome)
 */
static Outcome fill(Melt* m, JitIns i, Place* p, u32 r) {
    p->set = true;
    p->has = m->in[r];
    if (p->has)
        return GO_ON;
    if (!p->reg && !(p->reg = (u8)take_regs(m, 1)))
        return GIVE_UP;
    return put_move(m, i, p->reg, r);
}

/**
 * Get what is in a property or variable into a register.
 * @param m (Melt*)
 * @param i (JitIns)
 * @param r (u32)
 * @param p (const Place*)
 * @return (Outcome)
 */
static Outcome take(Melt* m, JitIns i, u32 r, const Place* p) {
    if (!p->set)
        return GIVE_UP;
    if (!p->has)
        return put_move(m, i, r, p->reg);
    m->in[r] = p->has;
    return GO_ON;
}

/**
 * Start leaving out an allocation.
 * @param m (Melt*)
 * @param i (JitIns)
 * @return (Outcome)
 */
static Outcome begin_thing(Melt* m, JitIns i) {
    if (m->nthings == MAX_THINGS)
        return GIVE_UP;
    Thing* t = &m->things[m->nthings];
    *t       = (Thing){.op = i.op, .pc = i.pc};
    if (i.op != OP_NEWOBJ && i.p[2] != 0xFFFF) {
        Outcome o = fill(m, i, &t->outer, i.p[2]);
        if (o != GO_ON)
            return o;
    }
    if (i.op == OP_CLOSURE)
        t->code = (const FnCode*)vptr(i.c->consts[(u32)i.x << 16 | i.p[3]]);
    if (i.op == OP_NEWENV) {
        t->n = i.p[3];
        for (u32 k = 0; i.x && k < t->n; k++) {
            t->slots[k].set = true;
            if (!(t->slots[k].reg = (u8)take_regs(m, 1)))
                return GIVE_UP;
            put_real(m, i, (u16[]){OP_LOADV, t->slots[k].reg, (u16)JS_UNDEFINED});
        }
    }
    m->in[i.p[1]] = (Content)++m->nthings;
    return GO_ON;
}

/**
 * Tell whether an instruction makes something that may be left out.
 * @param m (const Melt*)
 * @param i (JitIns)
 * @return (bool)
 */
static bool can_leave_out(const Melt* m, JitIns i) {
    if (i.op != OP_NEWOBJ && i.op != OP_CLOSURE && !(i.op == OP_NEWENV && i.p[3] <= MAX_SLOTS))
        return false;
    for (u32 k = 0; k < m->nmade; k++)
        if (m->made[k] == i.pc)
            return false;
    return true;
}

/**
 * Find the property of an object that is left out.
 * @param t (Thing*)
 * @param key (PropKey)
 * @return (Place*) NULL when it has none of that name
 */
static Place* find_property(Thing* t, PropKey key) {
    for (u32 k = 0; k < t->n; k++)
        if (t->slots[k].key == key)
            return &t->slots[k];
    return NULL;
}

/**
 * Read or write a property of an object that is left out.
 * @param m (Melt*)
 * @param i (JitIns)
 * @param t (Thing*)
 * @return (Outcome) TRY_AGAIN when the object has to be made for that
 */
static Outcome use_object(Melt* m, JitIns i, Thing* t) {
    PropKey key = i.c->ics[(u32)i.x << 16 | i.p[3]].key;
    Place* p    = find_property(t, key);
    Content own = (Content)(t - m->things + 1);
    switch (i.op) {
    case OP_INITFIELD:
        if (!p && t->n == MAX_SLOTS)
            return keep(m, own);
        if (!p) {
            p      = &t->slots[t->n++];
            p->key = key;
        }
        return fill(m, i, p, i.p[2]);
    case OP_PUTFIELD:
    case OP_PUTFIELD1:
        return p ? fill(m, i, p, i.p[2]) : keep(m, own);
    case OP_GETFIELD:
    case OP_GETFIELD1:
        return p ? take(m, i, i.p[1], p) : keep(m, own);
    default: {
        if (!p)
            return keep(m, own);
        Outcome o         = take(m, i, i.p[1], p);
        m->in[i.p[1] + 1] = own;
        return o;
    }
    }
}

/**
 * Find a variable, or the way to it from the first environment that is a real one.
 * @param m (Melt*)
 * @param i (JitIns)
 * @param base (u32*)
 * @param hops (u32*)
 * @return (Place*) or NULL
 */
static Place* find_variable(Melt* m, JitIns i, u32* base, u32* hops) {
    bool put_it = i.op == OP_PUTENV || i.op == OP_PUTENVC;
    *base       = put_it ? i.p[1] : i.p[2];
    *hops       = i.x;
    for (Content c = m->in [*base]; c;) {
        Thing* t = &m->things[c - 1];
        if (!*hops)
            return &t->slots[put_it ? i.p[2] : i.p[3]];
        --*hops;
        *base = t->outer.reg;
        c     = t->outer.has;
    }
    return NULL;
}

/**
 * Append an instruction that uses a variable.
 * @param m (Melt*)
 * @param i (JitIns)
 * @return (Outcome)
 */
static Outcome use_variable(Melt* m, JitIns i) {
    u32 base, hops;
    bool puts   = i.op == OP_PUTENV || i.op == OP_PUTENVC;
    bool checks = i.op == OP_GETENVC || i.op == OP_PUTENVC;
    Place* p    = find_variable(m, i, &base, &hops);
    if (!p) {
        u16 units[5] = {(u16)(i.op | hops << 8), i.p[1], i.p[2], i.p[3], i.len > 4 ? i.p[4] : 0};
        units[puts ? 1 : 2] = (u16)base;
        if (puts && m->in[i.p[3]])
            return keep(m, m->in[i.p[3]]);
        return put_real(m, i, units);
    }
    if (checks && (!p->set || i.p[4] == 0xFFFF))
        return GIVE_UP;
    if (checks && !p->has) {
        Outcome o = put_real(m, i, (u16[]){OP_CHECKTDZ, p->reg, i.p[4]});
        if (o != GO_ON)
            return o;
    }
    return puts ? fill(m, i, p, i.p[3]) : take(m, i, i.p[1], p);
}

/**
 * Append the check in front of an inlined function, which is not needed when the closure is one
 * that is left out.
 * @param m (Melt*)
 * @param i (JitIns)
 * @return (Outcome)
 */
static Outcome use_function(Melt* m, JitIns i) {
    Content fn = m->in[i.p[1]], self = m->in[i.p[1] + 1];
    bool plain_this = i.p[2] && !(self && m->things[self - 1].op == OP_NEWOBJ);
    if (fn) {
        const Thing* t = &m->things[fn - 1];
        return t->op == OP_CLOSURE && t->code == m->f->codes[i.p[3]] && !plain_this ? GO_ON
                                                                                    : GIVE_UP;
    }
    if (plain_this && m->at[i.p[1] + 1] != m->at[i.p[1]] + 1)
        return GIVE_UP;
    return put_real(m, i, (u16[]){JOP_INLINE, i.p[1], plain_this, i.p[3], 0, 0});
}

/**
 * Append an instruction that has nothing to do with what is left out, or give the thing up that it
 * uses.
 * @param m (Melt*)
 * @param i (JitIns)
 * @return (Outcome)
 */
static Outcome use_other(Melt* m, JitIns i) {
    JitRegs r;
    u32 target;
    if (!jflow_known(i.op) || i.op == OP_CALL || i.op == OP_FILLUNDEF || jflow_ends(i.op) ||
        jflow_jump(i, &target))
        return GIVE_UP;
    jflow_regs(i, &r);
    for (u32 k = 0; k < r.nreads; k++)
        if (m->in[r.reads[k]])
            return keep(m, m->in[r.reads[k]]);
    for (u32 k = r.range; k < r.range + r.nrange; k++)
        if (m->in[k])
            return keep(m, m->in[k]);
    return put_real(m, i, i.p);
}

/**
 * Append what an instruction does to the stretch.
 * @param m (Melt*)
 * @param i (JitIns)
 * @return (Outcome)
 */
static Outcome melt_ins(Melt* m, JitIns i) {
    if (can_leave_out(m, i))
        return begin_thing(m, i);
    Content c;
    switch (i.op) {
    case OP_MOVE:
        if (!m->in[i.p[2]])
            return put_real(m, i, i.p);
        m->in[i.p[1]] = m->in[i.p[2]];
        return GO_ON;
    case OP_CHECKTDZ:
        return m->in[i.p[1]] ? GO_ON : put_real(m, i, i.p);
    case OP_GETENV:
    case OP_GETENVC:
    case OP_PUTENV:
    case OP_PUTENVC:
        return use_variable(m, i);
    case OP_INITFIELD:
    case OP_PUTFIELD:
    case OP_PUTFIELD1:
        c = m->in[i.p[1]];
        return c ? use_object(m, i, &m->things[c - 1]) : use_other(m, i);
    case OP_GETFIELD:
    case OP_GETFIELD1:
    case OP_GETMETH:
    case OP_GETMETH1:
        c = m->in[i.p[2]];
        if (c && m->things[c - 1].op != OP_NEWOBJ)
            return keep(m, c);
        return c ? use_object(m, i, &m->things[c - 1]) : use_other(m, i);
    case JOP_INLINE:
        return use_function(m, i);
    case JOP_ENVOF:
        c = m->in[i.p[2]];
        return c ? take(m, i, i.p[1], &m->things[c - 1].outer) : use_other(m, i);
    default:
        return use_other(m, i);
    }
}

/**
 * Follow what an instruction of the interpreter has become in the function with others inlined.
 * @param m (Melt*)
 * @param pc (u32) its start in f
 * @param end (u32) and its end
 * @return (Outcome)
 */
static Outcome melt_group(Melt* m, u32 pc, u32 end) {
    while (pc < end) {
        JitIns i = jit_ins(m->f, pc);
        m->work -= MIN(m->work, i.len);
        if (i.op == OP_JMP) {
            u32 target;
            jflow_jump(i, &target);
            if (target <= pc || target > end)
                return GIVE_UP;
            pc = target;
            continue;
        }
        Outcome o = melt_ins(m, i);
        if (o != GO_ON)
            return o;
        pc += i.len;
    }
    return GO_ON;
}

/**
 * Find the end of what an instruction of the interpreter has become.
 * @param f (const JitFlow*)
 * @param pc (u32)
 * @return (u32)
 */
static u32 group_end(const JitFlow* f, u32 pc) {
    u32 from = jit_origin(f, pc);
    while (pc < f->nbc && jit_origin(f, pc) == from)
        pc += jit_ins(f, pc).len;
    return pc;
}

/**
 * Tell whether a stretch may go on behind pc, an instruction of the interpreter.
 * @param m (const Melt*)
 * @param pc (u32)
 * @return (bool)
 */
static bool goes_on(const Melt* m, u32 pc) {
    const FnCode* c = m->f->c;
    for (u32 k = 0; k < c->nhandlers; k++)
        if (c->handlers[k].start == pc || c->handlers[k].end == pc || c->handlers[k].target == pc)
            return false;
    return pc < c->nbc;
}

/**
 * Tell whether nothing that is left out is used from an instruction of the interpreter on.
 * @param m (const Melt*)
 * @param pc (u32)
 * @return (bool)
 */
static bool all_gone(const Melt* m, u32 pc) {
    const u64* live = m->plain->live_in + (size_t)m->plain->ins_at[pc] * m->plain->words;
    for (u32 r = 0; r < m->plain->nregs; r++)
        if (m->in[r] && reg_in(live, r))
            return false;
    return true;
}

/**
 * Move what was written elsewhere to its place.
 * @param m (Melt*)
 * @param pc (u32) the instruction of the interpreter that is next
 * @return (void)
 */
static void put_back(Melt* m, u32 pc) {
    const u64* live = m->plain->live_in + (size_t)m->plain->ins_at[pc] * m->plain->words;
    for (u32 r = 0; r < m->plain->nregs; r++)
        if (m->at[r] != r && reg_in(live, r))
            put(m, (JitOrigin){.pc = pc}, (u16[]){OP_MOVE, (u16)r, m->at[r]}, 3);
}

/**
 * Write a stretch from pc on without the allocations that nobody else sees.
 * @param m (Melt*)
 * @param pc (u32) in f
 * @param end (u32*) where it ends
 * @return (Outcome) GO_ON when that is done
 */
static Outcome try_stretch(Melt* m, u32 pc, u32* end) {
    const JitFlow* f = m->f;
    u32 first        = pc;
    memset(m->in, 0, sizeof m->in);
    for (u32 r = 0; r <= JIT_MAX_REGS; r++)
        m->at[r] = (u8)r;
    m->nthings  = 0;
    m->next_reg = f->nregs;
    m->changed  = false;
    m->needed   = m->plain->live_in + (size_t)m->plain->ins_at[jit_origin(f, pc)] * m->plain->words;
    while (pc < f->nbc && pc - first < MAX_STRETCH && m->work) {
        u32 next  = group_end(f, pc);
        Outcome o = melt_group(m, pc, next);
        if (o != GO_ON)
            return o;
        if (!m->nthings || next == f->nbc)
            return GIVE_UP;
        if (all_gone(m, jit_origin(f, next))) {
            *end = next;
            put_back(m, jit_origin(f, next));
            return GO_ON;
        }
        if (!goes_on(m, jit_origin(f, next)))
            return GIVE_UP;
        pc = next;
    }
    return GIVE_UP;
}

/**
 * Append the jump behind `slow` and `slow` itself, lead there what goes wrong in the stretch, and
 * let the interpreter take over only where the stretch begins.
 * @param m (Melt*)
 * @param pc (u32) the stretch in f
 * @param end (u32)
 * @return (void)
 */
static void put_slow(Melt* m, u32 pc, u32 end) {
    const FnCode* c = m->f->c;
    u32 from = jit_origin(m->f, pc), to = jit_origin(m->f, end), n = to - from;
    u32 jump = (u32)m->out.n, slow = jump + jit_ins_len[OP_JMP], after = slow + n;
    put(m, (JitOrigin){.pc = from},
        (u16[]){OP_JMP, (u16)(after - jump), (u16)((after - jump) >> 16)}, 3);
    for (u32 at = m->start; at < jump; at++) {
        m->origin.p[at].pc       = from;
        m->origin.p[at].fallback = slow;
    }
    for (u32 at = m->start; at < jump; at += jit_ins_len[(u8)m->out.p[at]])
        if ((u8)m->out.p[at] == JOP_INLINE) {
            m->out.p[at + 4] = (u16)(slow - at);
            m->out.p[at + 5] = (u16)((slow - at) >> 16);
        }
    for (u32 at = from; at < to;) {
        u32 len = jit_ins_len[(u8)c->bc[at]];
        put(m, (JitOrigin){.pc = at, .cold = true}, c->bc + at, len);
        at += len;
    }
    for (u32 at = pc + 1; at < end; at++)
        m->moved[at] = slow + jit_origin(m->f, at) - from;
}

/**
 * Tell whether something in a part of the bytecode may be left out.
 * @param m (const Melt*)
 * @param pc (u32)
 * @param end (u32)
 * @return (bool)
 */
static bool worth_a_try(const Melt* m, u32 pc, u32 end) {
    while (pc < end) {
        JitIns i = jit_ins(m->f, pc);
        if (can_leave_out(m, i))
            return true;
        pc += i.len;
    }
    return false;
}

/**
 * Write the stretch that begins at pc, if there is one.
 * @param m (Melt*)
 * @param pc (u32)
 * @param next (u32) the end of the instruction of the interpreter that is there
 * @return (u32) its end, or 0
 */
static u32 melt_stretch(Melt* m, u32 pc, u32 next) {
    m->nmade = 0;
    m->start = (u32)m->out.n;
    for (u32 k = 0; k < MAX_TRIES && worth_a_try(m, pc, next); k++) {
        u32 end;
        Outcome o = try_stretch(m, pc, &end);
        if (o == GO_ON) {
            m->nregs = MAX(m->nregs, m->next_reg);
            put_slow(m, pc, end);
            return end;
        }
        m->out.n = m->origin.n = m->start;
        if (o == GIVE_UP)
            break;
    }
    return 0;
}

/**
 * Copy a part of the bytecode as it is.
 * @param m (Melt*)
 * @param pc (u32)
 * @param end (u32)
 * @return (void)
 */
static void copy_group(Melt* m, u32 pc, u32 end) {
    const JitFlow* f = m->f;
    u32 target;
    while (pc < end) {
        JitIns i       = jit_ins(f, pc);
        JitOrigin from = f->origin ? f->origin[pc] : (JitOrigin){.pc = pc};
        m->moved[pc]   = (u32)m->out.n;
        if (from.fallback)
            for (u32 k = 0; k < i.len; k++)
                vec_push(&m->fallbacks, (u32)m->out.n + k);
        if (jflow_jump(i, &target))
            vec_push(&m->jumps, pc);
        put(m, from, i.p, i.len);
        pc += i.len;
    }
}

/**
 * Give the function the new bytecode, with its jumps corrected.
 * @param m (Melt*)
 * @return (void)
 */
static void install(Melt* m) {
    JitFlow* f = m->f;
    for (size_t k = 0; k < m->fallbacks.n; k++) {
        JitOrigin* o = &m->origin.p[m->fallbacks.p[k]];
        o->fallback  = m->moved[o->fallback];
    }
    for (size_t k = 0; k < m->jumps.n; k++) {
        JitIns i = jit_ins(f, m->jumps.p[k]);
        u32 target;
        jflow_jump(i, &target);
        u32 from = m->moved[i.pc], d = m->moved[target] - from;
        m->out.p[from + i.len - 2] = (u16)d;
        m->out.p[from + i.len - 1] = (u16)(d >> 16);
    }
    jflow_replace(f, m->out.p, m->origin.p, (u32)m->out.n, m->moved);
    f->nregs    = m->nregs;
    m->out.p    = NULL;
    m->origin.p = NULL;
}

/**
 * Give a function bytecode without the allocations of what only it sees.
 * @param f (JitFlow*)
 * @return (void)
 */
void jmelt_objects(JitFlow* f) {
    Melt m = {.f = f, .nregs = f->nregs, .work = MAX_WORK};
    if (!worth_a_try(&m, 0, f->nbc))
        return;
    JitFlow plain;
    jflow_lives(&plain, f->c);
    m.plain    = &plain;
    m.moved    = xcalloc(f->nbc + 1, 4);
    u32 melted = 0;
    for (u32 pc = 0; pc < f->nbc;) {
        u32 next = group_end(f, pc), end = melt_stretch(&m, pc, next);
        if (end) {
            melted++;
            m.moved[pc] = m.start;
        } else
            copy_group(&m, pc, next);
        pc = end ? end : next;
    }
    m.moved[f->nbc] = (u32)m.out.n;
    if (melted && m.out.n <= JIT_MAX_UNITS) {
        install(&m);
        jit_melted += melted;
    }
    vec_free(&m.out);
    vec_free(&m.origin);
    vec_free(&m.jumps);
    vec_free(&m.fallbacks);
    free(m.moved);
    jflow_free(&plain);
}
