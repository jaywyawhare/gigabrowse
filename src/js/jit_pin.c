#include "jit_emit.h"
#include "typed.h"

enum { MAX_LOOPS = 256, NO_REG = UINT32_MAX };

enum { ROUNDS = 4096, ENTERED = 32 };

enum { MAX_WORK = 4 << 20, MAX_STEPS = 16 };

typedef struct Loop {
    u32 start, end;
    bool calm;
    u64 written[JIT_MAX_REGS / 64 + 1];
} Loop;

typedef struct Jumps {
    u32 first, last, n;
} Jumps;

typedef struct Pinning {
    JitFlow* f;
    VEC(Loop) loops;
    const Loop* of_pin[JIT_MAX_PINS];
    Jumps* jumps;
    u32 work, steps;
    VEC(u16) out;
    VEC(JitOrigin) origin;
} Pinning;

/**
 * Find the loops of a function: a jump back leads to the start of each.
 * @param p (Pinning*)
 * @return (void)
 */
static void find_loops(Pinning* p) {
    const JitFlow* f = p->f;
    u32* ends        = xcalloc(f->nbc, 4);
    u32 target;
    for (u32 pc = 0; pc < f->nbc;) {
        JitIns i = jit_ins(f, pc);
        pc += i.len;
        if (!jflow_jump(i, &target))
            continue;
        Jumps* to = &p->jumps[target];
        to->first = to->n++ ? to->first : i.pc;
        to->last  = i.pc;
        if (target <= i.pc)
            ends[target] = pc;
    }
    for (u32 pc = 0; pc < f->nbc; pc += jit_ins(f, pc).len)
        if (ends[pc] && p->loops.n < MAX_LOOPS)
            vec_push(&p->loops, ((Loop){.start = pc, .end = ends[pc]}));
    free(ends);
}

/**
 * Tell whether an instruction may be in a calm loop.
 * @param f (const JitFlow*)
 * @param i (JitIns)
 * @return (bool)
 */
static bool is_calm(const JitFlow* f, JitIns i) {
    if (i.op == OP_LOOP || i.op == JOP_INLINE || i.op == JOP_ENVOF ||
        (f->origin && f->origin[i.pc].cold))
        return true;
    if (i.op == OP_PUTELEM && (!i.x || i.x > 1 + JS_F64 || i.x == 1 + JS_F16))
        return false;
    if (i.op == OP_GETLEN) {
        u8 kind = i.c->ics[(u32)i.x << 16 | i.p[3]].kind;
        return kind == IC_NONE || kind == IC_GETTER;
    }
    return jinline_calm(i);
}

/**
 * Tell whether a loop is only entered at its start and runs nothing but its own code.
 * @param f (const JitFlow*)
 * @param l (const Loop*)
 * @return (bool)
 */
static bool loop_is_calm(const JitFlow* f, const Loop* l) {
    u32 target;
    if (jit_ins(f, l->start).op != OP_LOOP || jflow_unseen(f, l->start))
        return false;
    for (u32 k = 0; k < f->c->nhandlers; k++)
        if (f->handlers[k].target > l->start && f->handlers[k].target < l->end)
            return false;
    for (u32 pc = 0; pc < f->nbc;) {
        JitIns i    = jit_ins(f, pc);
        bool inside = pc >= l->start && pc < l->end;
        if (inside ? !is_calm(f, i)
                   : jflow_jump(i, &target) && target > l->start && target < l->end)
            return false;
        pc += i.len;
    }
    return true;
}

/**
 * Note which registers the instructions of a loop write.
 * @param f (const JitFlow*)
 * @param l (Loop*)
 * @return (void)
 */
static void find_writes(const JitFlow* f, Loop* l) {
    for (u32 pc = l->start; pc < l->end;) {
        JitIns i = jit_ins(f, pc);
        JitRegs r;
        jflow_regs(i, &r);
        for (u32 k = 0; k < r.nwrites; k++)
            l->written[r.writes[k] / 64] |= (u64)1 << r.writes[k] % 64;
        for (u32 k = 0; i.op == OP_FILLUNDEF && k < i.p[2]; k++)
            l->written[(i.p[1] + k) / 64] |= (u64)1 << (i.p[1] + k) % 64;
        pc += i.len;
    }
}

/**
 * Tell whether an instruction reads a character of a string by a method.
 * @param i (JitIns)
 * @return (bool)
 */
static bool reads_character(JitIns i) {
    JitIntrinsic id = jflow_intrinsic(i);
    return id >= JI_CHAR_CODE_AT && id <= JI_CHAR_AT;
}

/**
 * Say which array or string an instruction uses, and how.
 * @param i (JitIns)
 * @param want (JitPin*)
 * @return (bool)
 */
static bool uses_array(JitIns i, JitPin* want) {
    if (reads_character(i)) {
        *want      = (JitPin){.object = i.p[2] + 1u, .x = FB_ELEM_STRING};
        want->slot = i.x == JI_CHAR_AT ? JI_CHAR_AT : JI_CHAR_CODE_AT;
        return true;
    }
    if (i.op != OP_GETLEN && i.op != OP_GETELEM && i.op != OP_PUTELEM)
        return false;
    *want = (JitPin){.object = i.p[i.op == OP_PUTELEM ? 1 : 2], .x = i.x};
    if (i.op == OP_GETLEN) {
        want->x  = PIN_LENGTH;
        want->ic = &i.c->ics[(u32)i.x << 16 | i.p[3]];
        return true;
    }
    return i.x == FB_ELEM_STRING ? i.op == OP_GETELEM : i.x <= 1 + JS_F64 && i.x != 1 + JS_F16;
}

/**
 * Find a pin of a loop around an instruction, or NULL.
 * @param p (const Pinning*)
 * @param pc (u32)
 * @param want (const JitPin*)
 * @return (const JitPin*)
 */
static const JitPin* find_pin(const Pinning* p, u32 pc, const JitPin* want) {
    for (u32 k = 0; k < p->f->npins; k++) {
        const JitPin* pin = &p->f->pins[k];
        if (pin->object == want->object && pin->x == want->x && pin->from == want->from &&
            pin->hops == want->hops && pin->slot == want->slot &&
            ((!want->from && want->x != FB_ELEM_STRING) || pin->ic == want->ic) &&
            pc >= p->of_pin[k]->start && pc < p->of_pin[k]->end)
            return pin;
    }
    return NULL;
}

/**
 * Add a pin before a loop, with registers of its own; NULL when there is no room.
 * @param p (Pinning*)
 * @param l (const Loop*)
 * @param want (JitPin)
 * @return (const JitPin*)
 */
static const JitPin* add_pin(Pinning* p, const Loop* l, JitPin want) {
    JitFlow* f = p->f;
    if (f->npins == JIT_MAX_PINS || f->nregs + 2 > JIT_MAX_REGS)
        return NULL;
    want.at             = f->nregs;
    p->of_pin[f->npins] = l;
    f->pins[f->npins]   = want;
    f->nregs += 2;
    return &f->pins[f->npins++];
}

/**
 * Tell whether an instruction reads a method: it also writes the object behind it.
 * @param op (u8)
 * @return (bool)
 */
static bool is_method(u8 op) { return op == OP_GETMETH1 || op == OP_GETMETH2 || op == OP_GETMETH3; }

/**
 * Tell whether an instruction reads a property through a cache that a HOIST can use.
 * @param op (u8)
 * @return (bool)
 */
static bool is_field(u8 op) { return op == OP_GETFIELD1 || op == OP_GETFIELD2 || is_method(op); }

/**
 * Tell whether a loop may write to what a HOIST would read.
 * @param f (const JitFlow*)
 * @param l (const Loop*)
 * @param want (const JitPin*)
 * @return (bool)
 */
static bool changes(const JitFlow* f, const Loop* l, const JitPin* want) {
    if (want->from == OP_THIS || (want->from == OP_GETGLOBAL && want->x))
        return false;
    for (u32 pc = l->start; pc < l->end;) {
        JitIns i = jit_ins(f, pc);
        pc += i.len;
        bool env = i.op == OP_PUTENV || i.op == OP_PUTENVC;
        if (want->from == OP_GETENV ? env && i.p[2] == want->slot
                                    : i.op == OP_PUTFIELD1 || i.op == OP_PUTFIELD2 ||
                                          i.op == OP_INITFIELD || i.op == OP_PUTGLOBAL)
            return true;
    }
    return false;
}

/**
 * Tell whether an instruction that a HOIST does reads the register JitPin.object.
 * @param op (u8)
 * @return (bool)
 */
static bool reads_register(u8 op) {
    return op == OP_GETENV || op == OP_GETFIELD1 || op == OP_GETMETH3;
}

/**
 * Describe an instruction that a HOIST can do, but for the register it reads.
 * @param i (JitIns)
 * @param want (JitPin*)
 * @return (bool)
 */
static bool hoistable(JitIns i, JitPin* want) {
    *want = (JitPin){.from = i.op};
    if (is_field(i.op)) {
        want->from   = i.op == OP_GETMETH3 ? OP_GETMETH3 : OP_GETFIELD1;
        want->object = i.p[2];
        want->ic     = &i.c->ics[(u32)i.x << 16 | i.p[3]];
        return want->ic->kind == IC_OWN || want->ic->kind == IC_PROTO;
    }
    switch (i.op) {
    case OP_THIS:
        return true;
    case OP_GETGLOBAL:
        want->ic = &i.c->ics[(u32)i.x << 16 | i.p[2]];
        want->x  = jflow_constant(i) != 0;
        return want->ic->kind == IC_BOX || want->ic->kind == IC_OWN;
    case OP_GETENV:
    case OP_GETENVC:
        want->from   = OP_GETENV;
        want->object = i.p[2];
        want->hops   = i.x;
        want->slot   = i.p[3];
        return true;
    default:
        return false;
    }
}

/**
 * Find the instruction of a loop that wrote a register last before pc is reached, on every way.
 * @param p (Pinning*)
 * @param l (const Loop*)
 * @param pc (u32)
 * @param reg (u32)
 * @param def (JitIns*)
 * @return (bool)
 */
static bool last_write(Pinning* p, const Loop* l, u32 pc, u32 reg, JitIns* def) {
    def->p = NULL;
    if (p->work < pc - l->start)
        return false;
    p->work -= pc - l->start;
    for (u32 at = l->start; at < pc;) {
        JitIns i = jit_ins(p->f, at);
        JitRegs r;
        jflow_regs(i, &r);
        for (u32 k = 0; k < r.nwrites; k++)
            if (r.writes[k] == reg)
                *def = i;
        if (i.op == OP_FILLUNDEF && reg >= i.p[1] && reg - i.p[1] < i.p[2])
            *def = i;
        at += i.len;
    }
    for (u32 at = def->p ? def->pc + 1 : pc; def->p && at <= pc; at++)
        if (p->jumps[at].n && (p->jumps[at].first <= def->pc || p->jumps[at].last >= pc))
            return false;
    return def->p != NULL;
}

static u32 steady(Pinning* p, const Loop* l, u32 pc, u32 reg, bool add);

/**
 * Do what steady() does for the register that an instruction reads first.
 * @param p (Pinning*)
 * @param l (const Loop*)
 * @param i (JitIns)
 * @param add (bool)
 * @return (u32)
 */
static u32 steady_before(Pinning* p, const Loop* l, JitIns i, bool add) {
    p->steps++;
    u32 reg = steady(p, l, i.pc, i.p[2], add);
    p->steps--;
    return reg;
}

/**
 * Find a register that has the same value all through a loop as `reg` has at pc: the register
 * itself, or one that a HOIST fills.
 * @param p (Pinning*)
 * @param l (const Loop*) a loop around pc
 * @param pc (u32)
 * @param reg (u32)
 * @param add (bool) make new ones
 * @return (u32) NO_REG when there is none, or finding it would take too long
 */
static u32 steady(Pinning* p, const Loop* l, u32 pc, u32 reg, bool add) {
    if (!reg_in(l->written, reg))
        return reg;
    JitIns def;
    if (p->steps == MAX_STEPS || !last_write(p, l, pc, reg, &def))
        return NO_REG;
    if (def.op == OP_MOVE || (is_method(def.op) && reg == def.p[1] + 1u))
        return steady_before(p, l, def, add);
    JitPin want;
    if (def.p[1] != reg || !hoistable(def, &want))
        return NO_REG;
    if (reads_register(want.from)) {
        want.object = steady_before(p, l, def, add);
        if (want.object == NO_REG)
            return NO_REG;
    }
    const JitPin* pin = find_pin(p, pc, &want);
    if (!pin && add && !changes(p->f, l, &want))
        pin = add_pin(p, l, want);
    return pin ? pin->at : NO_REG;
}

/**
 * Find the string whose character an instruction reads, and note which method it calls for that.
 * @param p (Pinning*)
 * @param l (const Loop*)
 * @param i (JitIns)
 * @param want (JitPin*) its object is what the instruction reads, and becomes a register that has
 * the same all through the loop
 * @param add (bool)
 * @return (bool)
 */
static bool steady_object(Pinning* p, const Loop* l, JitIns i, JitPin* want, bool add) {
    JitIns def, self;
    if (i.op == OP_CALL) {
        if (!last_write(p, l, i.pc, i.p[2], &def) || !last_write(p, l, i.pc, i.p[2] + 1u, &self) ||
            def.op != OP_GETMETH3 || def.pc != self.pc)
            return false;
        want->ic = &def.c->ics[(u32)def.x << 16 | def.p[3]];
    }
    want->object = steady(p, l, i.pc, want->object, add);
    return want->object != NO_REG;
}

/**
 * Find the pin that an instruction can use.
 * @param p (Pinning*)
 * @param i (JitIns)
 * @return (const JitPin*) NULL when there is none
 */
static const JitPin* pin_for(Pinning* p, JitIns i) {
    JitPin want;
    if (!uses_array(i, &want))
        return NULL;
    u32 object = want.object;
    for (size_t k = 0; k < p->loops.n; k++) {
        const Loop* l = &p->loops.p[k];
        if (!l->calm || i.pc < l->start || i.pc >= l->end)
            continue;
        want.object       = object;
        const JitPin* pin = steady_object(p, l, i, &want, false) ? find_pin(p, i.pc, &want) : NULL;
        if (pin)
            return pin;
    }
    return NULL;
}

/**
 * Choose what to find out before a calm loop.
 * @param p (Pinning*)
 * @param l (Loop*)
 * @return (void)
 */
static void choose_pins(Pinning* p, Loop* l) {
    for (u32 pc = l->start; pc < l->end;) {
        JitIns i = jit_ins(p->f, pc);
        JitPin want;
        pc += i.len;
        if (!uses_array(i, &want) || pin_for(p, i))
            continue;
        if (steady_object(p, l, i, &want, true) && !find_pin(p, i.pc, &want) && add_pin(p, l, want))
            l->calm = true;
    }
}

/**
 * Read the properties that a calm loop does not change before it, with room for `spare` other pins.
 * @param p (Pinning*)
 * @param l (const Loop*)
 * @param spare (u32)
 * @return (void)
 */
static void choose_fields(Pinning* p, const Loop* l, u32 spare) {
    for (u32 pc = l->start; l->calm && pc < l->end && p->f->npins + spare < JIT_MAX_PINS;) {
        JitIns i = jit_ins(p->f, pc);
        if (is_field(i.op) || (i.op == OP_GETGLOBAL && !jflow_constant(i)))
            steady(p, l, pc + i.len, i.p[1], true);
        pc += i.len;
    }
}

/**
 * Tell whether nothing in a calm loop depends on what the interpreter has learned about objects.
 * @param f (const JitFlow*)
 * @param l (const Loop*)
 * @return (bool)
 */
static bool only_numbers(const JitFlow* f, const Loop* l) {
    for (u32 pc = l->start; pc < l->end;) {
        JitIns i = jit_ins(f, pc);
        if (i.op != OP_LOOP && i.op != OP_MOVE && i.op != OP_LOADK && i.op != OP_LOADI &&
            i.op != OP_JMP && i.op != OP_GETENV && i.op != OP_PUTENV && !jinline_maths(i.op))
            return false;
        pc += i.len;
    }
    return true;
}

/**
 * Let a calm loop count its rounds in a register.
 * @param p (Pinning*)
 * @param l (Loop*)
 * @return (void)
 */
static void choose_counter(Pinning* p, Loop* l) {
    const JitPin want = {.from = OP_LOOP};
    if ((l->calm || only_numbers(p->f, l)) && !find_pin(p, l->start, &want) && add_pin(p, l, want))
        l->calm = true;
}

/**
 * Append an instruction.
 * @param p (Pinning*)
 * @param from (JitOrigin)
 * @param units (const u16*)
 * @param n (u32)
 * @return (void)
 */
static void put(Pinning* p, JitOrigin from, const u16* units, u32 n) {
    for (u32 k = 0; k < n; k++) {
        vec_push(&p->out, units[k]);
        vec_push(&p->origin, from);
    }
}

/**
 * Append an instruction as it is, or one that takes what a HOIST has read.
 * @param p (Pinning*)
 * @param i (JitIns)
 * @param from (JitOrigin)
 * @return (void)
 */
static void put_plain(Pinning* p, JitIns i, JitOrigin from) {
    JitPin want;
    const JitPin* pin = NULL;
    if (from.calm && hoistable(i, &want) && !(want.from == OP_GETGLOBAL && want.x))
        for (size_t k = 0; k < p->loops.n && !pin; k++) {
            const Loop* l = &p->loops.p[k];
            if (!l->calm || i.pc < l->start || i.pc >= l->end)
                continue;
            JitPin steadied = want;
            if (reads_register(want.from))
                steadied.object = steady(p, l, i.pc, want.object, false);
            pin = steadied.object == NO_REG ? NULL : find_pin(p, i.pc, &steadied);
        }
    if (!pin) {
        put(p, from, i.p, i.len);
        return;
    }
    if (is_method(i.op) && i.p[1] + 1 != i.p[2])
        put(p, from, (u16[]){OP_MOVE, i.p[1] + 1, i.p[2]}, 3);
    u16 x = i.op == OP_GETENV || i.op == OP_THIS ? 0 : 1 << 8;
    put(p, from,
        (u16[]){JOP_HOISTED | x, i.p[1], (u16)pin->at,
                reads_register(want.from) ? i.p[2] : (u16)pin->at},
        4);
}

/**
 * Append an instruction as it is, or with the registers of a pin.
 * @param p (Pinning*)
 * @param i (JitIns)
 * @param from (JitOrigin)
 * @return (void)
 */
static void put_ins(Pinning* p, JitIns i, JitOrigin from) {
    const JitPin count = {.from = OP_LOOP}, *rounds = find_pin(p, i.pc, &count);
    if (i.op == OP_LOOP && rounds) {
        put(p, from, (u16[]){JOP_ROUND, (u16)rounds->at, (u16)rounds->at}, 3);
        return;
    }
    const JitPin* pin = pin_for(p, i);
    if (!pin) {
        put_plain(p, i, from);
        return;
    }
    u16 at = (u16)pin->at, x = (u16)(i.x << 8);
    if (i.op == OP_GETLEN)
        put(p, from, (u16[]){JOP_LENPIN, i.p[1], i.p[2], at}, 4);
    else if (i.op == OP_CALL)
        put(p, from, (u16[]){JOP_CHARPIN | x, i.p[1], i.p[2], i.p[2] + 1, i.p[2] + 2, at, at + 1},
            7);
    else
        put(p, from,
            (u16[]){x | (i.op == OP_GETELEM ? JOP_GETPIN : JOP_PUTPIN), i.p[1], i.p[2], i.p[3], at,
                    at + 1},
            6);
}

/**
 * Correct the distances of all jumps in the new bytecode.
 * @param p (Pinning*)
 * @param moved (const u32*) where each unit went; for loops that is the first PIN
 * @return (void)
 */
static void aim_jumps(Pinning* p, const u32* moved) {
    const JitFlow* f = p->f;
    u32 target;
    for (u32 pc = 0; pc < f->nbc;) {
        JitIns i = jit_ins(f, pc);
        pc += i.len;
        if (!jflow_jump(i, &target))
            continue;
        u32 from = moved[i.pc], to = moved[target], at = from + i.len - 2;
        for (u8 op; target <= i.pc && ((op = (u8)p->out.p[to]) == JOP_PIN || op == JOP_HOIST);)
            to += jit_ins_len[op];
        p->out.p[at]     = (u16)(to - from);
        p->out.p[at + 1] = (u16)((to - from) >> 16);
    }
}

/**
 * Write the bytecode with the pins that were chosen.
 * @param p (Pinning*)
 * @return (void)
 */
static void rewrite(Pinning* p) {
    JitFlow* f = p->f;
    u32* moved = xcalloc(f->nbc + 1, 4);
    for (u32 pc = 0; pc < f->nbc;) {
        JitIns i       = jit_ins(f, pc);
        JitOrigin from = f->origin ? f->origin[pc] : (JitOrigin){.pc = pc};
        moved[pc]      = (u32)p->out.n;
        for (u32 k = 0; k < f->npins; k++)
            if (p->of_pin[k]->start == pc) {
                const JitPin* pin = &f->pins[k];
                if (pin->from)
                    put(p, from, (u16[]){JOP_HOIST, (u16)pin->at, (u16)k}, 3);
                else
                    put(p, from,
                        (u16[]){(u16)(JOP_PIN | pin->x << 8), (u16)pin->object, (u16)pin->at,
                                (u16)(pin->at + 1), (u16)k},
                        5);
            }
        for (size_t k = 0; k < p->loops.n; k++)
            from.calm |= p->loops.p[k].calm && pc >= p->loops.p[k].start && pc < p->loops.p[k].end;
        put_ins(p, i, from);
        pc += i.len;
    }
    moved[f->nbc] = (u32)p->out.n;
    aim_jumps(p, moved);
    for (u32 k = 0; k < f->npins; k++) {
        f->pins[k].start = moved[p->of_pin[k]->start];
        f->pins[k].end   = moved[p->of_pin[k]->end];
    }
    for (size_t k = 0; k < p->origin.n; k++)
        if (p->origin.p[k].fallback)
            p->origin.p[k].fallback = moved[p->origin.p[k].fallback];
    jflow_replace(f, p->out.p, p->origin.p, (u32)p->out.n, moved);
    free(moved);
}

/**
 * Give a function bytecode in which calm loops find out about their arrays before they start.
 * @param f (JitFlow*)
 * @return (void)
 */
void jpin_loops(JitFlow* f) {
    Pinning p = {.f = f, .work = MAX_WORK, .jumps = xcalloc(f->nbc + 1, sizeof(Jumps))};
    find_loops(&p);
    for (size_t k = 0; k < p.loops.n; k++)
        if (loop_is_calm(f, &p.loops.p[k])) {
            find_writes(f, &p.loops.p[k]);
            choose_pins(&p, &p.loops.p[k]);
            choose_counter(&p, &p.loops.p[k]);
            choose_fields(&p, &p.loops.p[k], 8);
        }
    p.work = MAX_WORK;
    if (f->npins)
        rewrite(&p);
    vec_free(&p.loops);
    free(p.jumps);
}

/**
 * Find out where the elements of a typed array are and how many: up to 2^31 of them.
 * @param a (Asm*)
 * @param type (u32)
 * @param o (u32)
 * @param at (u32)
 * @param n (u32)
 * @param none (Label)
 * @return (void)
 */
static void pin_typed(Asm* a, u32 type, u32 o, u32 at, u32 n, Label none) {
    a_ldr(a, 0, 1, o, OFF(JSTyped, type));
    a_cmpi(a, 0, 1, type);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 3, 2, o, OFF(JSTyped, len));
    a_lsri(a, 1, 2, 31);
    a_cbnz(a, 1, 1, none);
    a_ldr(a, 3, 3, o, OFF(JSTyped, buf));
    a_ldr(a, 3, 4, o, OFF(JSTyped, end));
    a_ldr(a, 3, 5, 3, OFF(JSBuffer, len));
    a_cmp(a, 1, 4, 5);
    a_bcc(a, CC_HI, none);
    a_ldr(a, 3, 5, 3, OFF(JSBuffer, data));
    a_ldr(a, 3, 4, o, OFF(JSTyped, off));
    a_add(a, 1, at, 5, 4);
    a_mov(a, n, 2);
}

/**
 * Load the length of the typed array in o, tagged, unless scripts have changed what `length`
 * does. x0 to x5 are lost.
 * @param a (Asm*)
 * @param ic (const IC*)
 * @param o (u32)
 * @param n (u32)
 * @param none (Label) where to go otherwise
 * @return (void)
 */
void emit_typed_length(Asm* a, const IC* ic, u32 o, u32 n, Label none) {
    a_imm(a, 5, (u64)(uintptr_t)ic);
    a_ldr(a, 3, 1, o, OFF(JSObject, shape));
    a_ldr(a, 3, 2, 5, OFF(IC, shape));
    a_cmp(a, 1, 1, 2);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 2, 2, 5, OFF(IC, epoch) - 4);
    a_lsri32(a, 1, 2, 24);
    a_cmpi(a, 0, 1, IC_GETTER);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 2, 1, 5, OFF(IC, epoch));
    a_ldr(a, 2, 3, X_RT, OFF(JSRuntime, epoch));
    a_cmp(a, 0, 1, 3);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 3, 5, 5, OFF(IC, holder));
    a_cbz(a, 1, 5, none);
    a_ldr(a, 3, 5, 5, OFF(JSObject, slots));
    a_ubfx(a, 2, 2, 0, 24);
    a_ldrx(a, 3, 5, 5, 2);
    a_ldr(a, 3, 5, 5, OFF(Accessor, get));
    a_cmpi(a, 1, 5, (u32)JS_UNDEFINED);
    a_bcc(a, CC_EQ, none);
    a_ldr(a, 2, 1, 5, 0);
    a_andi(a, 0, 1, 0xFF00FF, 1);
    a_imm(a, 2, (u32)C_NATIVE << 16 | T_OBJECT);
    a_cmp(a, 0, 0, 2);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 3, 5, 5, OFF(JSNativeFn, fn));
    a_imm(a, 2, (u64)(uintptr_t)jt_length_getter);
    a_cmp(a, 1, 5, 2);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 3, 3, o, OFF(JSTyped, buf));
    a_ldr(a, 3, 4, o, OFF(JSTyped, end));
    a_ldr(a, 3, 5, 3, OFF(JSBuffer, len));
    a_cmp(a, 1, 4, 5);
    a_bcc(a, CC_HI, none);
    a_ldr(a, 3, 2, o, OFF(JSTyped, len));
    a_lsri(a, 1, 2, 31);
    a_cbnz(a, 1, 1, none);
    a_tag_int(a, n, 2);
}

/**
 * Find out the length of an array, a string or a typed array.
 * @param a (Asm*)
 * @param ic (const IC*)
 * @param o (u32) a cell
 * @param n (u32)
 * @param none (Label)
 * @return (void)
 */
static void pin_length(Asm* a, const IC* ic, u32 o, u32 n, Label none) {
    Label string = label_new(a), array = label_new(a), done = label_new(a);
    a_ldr(a, 2, 1, o, 0);
    a_andi(a, 0, 1, 0xFF00FF, 1);
    a_ubfx(a, 1, 1, 0, 8);
    a_cmpi(a, 0, 1, T_STRING);
    a_bcc(a, CC_EQ, string);
    a_imm(a, 1, (u32)C_ARRAY << 16 | T_OBJECT);
    a_cmp(a, 0, 0, 1);
    a_bcc(a, CC_EQ, array);
    a_imm(a, 1, (u32)C_TYPEDARRAY << 16 | T_OBJECT);
    a_cmp(a, 0, 0, 1);
    a_bcc(a, CC_NE, none);
    emit_typed_length(a, ic, o, n, none);
    a_b(a, done);
    bind(a, string);
    a_ldr(a, 2, 1, o, OFF(Cell, aux));
    a_tag_int(a, n, 1);
    a_b(a, done);
    bind(a, array);
    a_ldr(a, 2, 1, o, OFF(JSObject, len));
    a_cmpi(a, 0, 1, 0);
    a_bcc(a, CC_LT, none);
    a_tag_int(a, n, 1);
    bind(a, done);
}

/**
 * Find out what a pin stands for.
 * @param a (Asm*)
 * @param cx (JSContext*)
 * @param pin (const JitPin*)
 * @param o (u32) the object, or any value
 * @param at (u32)
 * @param n (u32)
 * @return (void)
 */
static void pin_values(Asm* a, JSContext* cx, const JitPin* pin, u32 o, u32 at, u32 n) {
    Label none = label_new(a);
    a_movz(a, at, 0, 0);
    a_movz(a, n, 0, 0);
    a_not_cell(a, 0, o);
    a_cbnz(a, 1, 0, none);
    if (pin->x == PIN_LENGTH)
        pin_length(a, pin->ic, o, at, none);
    else if (pin->x == FB_ELEM_STRING)
        pin_characters(a, cx, pin, o, at, n, none);
    else {
        a_ldr(a, 2, 0, o, 0);
        if (pin->x) {
            a_andi(a, 0, 0, 0xFF00FF, 1);
            a_imm(a, 1, (u32)C_TYPEDARRAY << 16 | T_OBJECT);
        } else {
            a_imm(a, 1, 0xFF | (u32)(OF_EXOTIC | OF_SPARSE) << 24);
            a_and(a, 0, 0, 0, 1);
            a_imm(a, 1, T_OBJECT);
        }
        a_cmp(a, 0, 0, 1);
        a_bcc(a, CC_NE, none);
        if (pin->x)
            pin_typed(a, pin->x - 1u, o, at, n, none);
        else {
            a_ldr(a, 3, at, o, OFF(JSObject, elems));
            a_ldr(a, 2, n, o, OFF(JSObject, nelems));
        }
    }
    bind(a, none);
}

/**
 * Read a property as its cache says; 0 when the cache does not know. x0 to x5 are lost.
 * @param a (Asm*)
 * @param ic (const IC*)
 * @param to (u32) x2 has the object, or any value
 * @param global (bool) x2 has the global object, whose variables others may come to hide
 * @return (void)
 */
static void hoist_property(Asm* a, const IC* ic, u32 to, bool global) {
    Label none = label_new(a), own = label_new(a);
    a_movz(a, to, 0, 0);
    a_not_cell(a, 0, 2);
    a_cbnz(a, 1, 0, none);
    a_imm(a, 3, (u64)(uintptr_t)ic);
    a_ldr(a, 3, 0, 2, OFF(JSObject, shape));
    a_ldr(a, 3, 1, 3, OFF(IC, shape));
    a_cmp(a, 1, 0, 1);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 2, 0, 3, OFF(IC, epoch) - 4);
    a_lsri32(a, 1, 0, 24);
    a_cmpi(a, 0, 1, IC_OWN);
    if (!global)
        a_bcc(a, CC_EQ, own);
    else
        a_bcc(a, CC_NE, none);
    a_ldr(a, 2, 4, X_RT, OFF(JSRuntime, epoch));
    a_ldr(a, 2, 5, 3, OFF(IC, epoch));
    a_cmp(a, 0, 4, 5);
    a_bcc(a, CC_NE, none);
    if (global)
        a_b(a, own);
    a_cmpi(a, 0, 1, IC_PROTO);
    a_bcc(a, CC_NE, none);
    a_ldr(a, 3, 2, 3, OFF(IC, holder));
    bind(a, own);
    a_ubfx(a, 0, 0, 0, 24);
    a_ldr(a, 3, 2, 2, OFF(JSObject, slots));
    a_ldrx(a, 3, to, 2, 0);
    bind(a, none);
}

/**
 * Read a variable or property before a loop; 0 when that needs more than a look. x0 to x5 are lost.
 * @param j (Jit*)
 * @param pin (const JitPin*)
 * @param o (u32) the environment or object, else unused
 * @param to (u32)
 * @return (void)
 */
static void hoist_value(Jit* j, const JitPin* pin, u32 o, u32 to) {
    Asm* a = &j->a;
    if (pin->from == OP_LOOP) {
        a_ldr(a, 2, 0, X_RT, OFF(JSRuntime, budget));
        a_subi(a, 0, 0, 0, ENTERED);
        a_str(a, 2, 0, X_RT, OFF(JSRuntime, budget));
        a_movz(a, to, ROUNDS, 0);
        return;
    }
    if (pin->from == OP_THIS) {
        a_ldr(a, 3, to, X_FRAME, OFF(Frame, this_val));
        return;
    }
    if (pin->from == OP_GETGLOBAL && pin->x) {
        a_imm(a, to, pin->ic->box->v);
        return;
    }
    if (pin->from == OP_GETGLOBAL && pin->ic->kind == IC_BOX) {
        a_imm(a, 0, (u64)(uintptr_t)pin->ic->box);
        a_ldr(a, 3, to, 0, OFF(Box, v));
        return;
    }
    if (pin->from == OP_GETENV) {
        for (u32 hops = pin->hops; hops; hops--) {
            a_ldr(a, 3, 0, o, OFF(Env, parent));
            o = 0;
        }
        a_ldr(a, 3, to, o, OFF(Env, v) + 8 * pin->slot);
        return;
    }
    if (pin->from == OP_GETMETH3) {
        Label none = label_new(a);
        a_movz(a, 2, 0, 0);
        a_not_cell(a, 0, o);
        a_cbnz(a, 1, 0, none);
        a_ldr(a, 0, 0, o, OFF(Cell, type));
        a_cmpi(a, 0, 0, T_STRING);
        a_bcc(a, CC_NE, none);
        a_imm(a, 2, j->c->script->cx->in[I_StringPrototype]);
        bind(a, none);
    } else if (pin->from == OP_GETGLOBAL)
        a_imm(a, 2, (u64)(uintptr_t)j->c->script->cx->global);
    else
        a_mov(a, 2, o);
    hoist_property(a, pin->ic, to, pin->from == OP_GETGLOBAL);
}

/**
 * Compile HOIST: read a variable or property before a loop.
 * @param j (Jit*)
 * @return (void)
 */
void emit_hoist(Jit* j) {
    const JitPin* pin = &j->f.pins[j->i.p[2]];
    u32 o = reads_register(pin->from) ? use_box(j, pin->object) : 0, to = new_g(j);
    hoist_value(j, pin, o, to);
    def_box(j, j->i.p[1], to);
}

/**
 * Stub: it is time to look at the clock, which the interpreter does.
 * @param j (Jit*)
 * @param s (const Stub*)
 * @return (void)
 */
static void stub_rounds(Jit* j, const Stub* s) {
    Asm* a = &j->a;
    a_ldr(a, 2, 0, X_RT, OFF(JSRuntime, budget));
    a_imm(a, 1, ROUNDS);
    a_sub(a, 0, 0, 0, 1);
    a_str(a, 2, 0, X_RT, OFF(JSRuntime, budget));
    stub_leave(j, s);
}

/**
 * Compile ROUND: a loop that counts down in a register to the next look at the clock.
 * @param j (Jit*)
 * @return (void)
 */
void emit_round(Jit* j) {
    u32 n = use_box(j, j->i.p[2]), left = new_g(j);
    Stub* s = new_stub(j, stub_rounds);
    a_subsi(&j->a, 0, left, n, 1);
    a_bcc(&j->a, CC_MI, s->at);
    def_box(j, j->i.p[1], left);
}

/**
 * Compile HOISTED: take what was read before the loop.
 * @param j (Jit*)
 * @return (void)
 */
void emit_hoisted(Jit* j) {
    const u16* p = j->i.p;
    if (j->i.x && j->t[p[2]] & TY_EMPTY)
        a_cbz(&j->a, 1, use_box(j, p[2]), bail(j));
    def_copy(j, p[1], p[2]);
}

/**
 * Compile PIN: find out where the elements of an object are, or its length.
 * @param j (Jit*)
 * @return (void)
 */
void emit_pin(Jit* j) {
    const u16* p = j->i.p;
    u32 o        = use_box(j, p[1]);
    if (j->i.x == FB_ELEM_STRING) {
        Call flatten = {jh_flatten, {WORD(j->c->script->cx), VALUE(p[1])}, RES_PLAIN};
        u32 st       = slow_call(j, flatten, NOREG);
        pin_flatten(&j->a, o, slow_label(j, st));
        rejoin(j, st);
    }
    u32 at = new_g(j), n = new_g(j);
    pin_values(&j->a, j->c->script->cx, &j->f.pins[p[4]], o, at, n);
    def_box(j, p[2], at);
    def_box(j, p[3], n);
}

/**
 * For an entry at pc: find out again what the loops around it rely on and put it into memory.
 * @param j (Jit*)
 * @param pc (u32)
 * @param live (const u64*)
 * @return (void)
 */
void emit_entry_pins(Jit* j, u32 pc, const u64* live) {
    Asm* a     = &j->a;
    u32 needed = 0;
    for (u32 k = j->f.npins; k--;) {
        const JitPin* pin = &j->f.pins[k];
        if (pc >= pin->start && pc < pin->end &&
            (reg_in(live, pin->at) || reg_in(live, pin->at + 1)))
            needed |= 1u << k;
        for (u32 of = 0; of < k && needed >> k & 1; of++)
            if (j->f.pins[of].at == pin->object && (!pin->from || reads_register(pin->from)))
                needed |= 1u << of;
    }
    for (u32 k = 0; k < j->f.npins; k++) {
        const JitPin* pin = &j->f.pins[k];
        if (!(needed >> k & 1))
            continue;
        a_ldr(a, 3, 8, X_REGS, MEM(pin->object));
        if (pin->from) {
            hoist_value(j, pin, 8, 9);
            a_str(a, 3, 9, X_REGS, MEM(pin->at));
            continue;
        }
        if (pin->x == FB_ELEM_STRING) {
            Label rope = label_new(a), flat = label_new(a);
            pin_flatten(a, 8, rope);
            a_b(a, flat);
            bind(a, rope);
            a_imm(a, 0, (u64)(uintptr_t)j->c->script->cx);
            a_mov(a, 1, 8);
            a_imm(a, 16, (u64)(uintptr_t)jh_flatten);
            a_call(a, 16);
            a_ldr(a, 3, 8, X_REGS, MEM(pin->object));
            bind(a, flat);
        }
        pin_values(a, j->c->script->cx, pin, 8, 9, 10);
        a_str(a, 3, 9, X_REGS, MEM(pin->at));
        a_str(a, 3, 10, X_REGS, MEM(pin->at + 1));
    }
}

/**
 * Compile LENPIN: 0 stands for a length that has to be asked for.
 * @param j (Jit*)
 * @return (void)
 */
static void pinned_length(Jit* j) {
    const u16* p = j->i.p;
    if (j->t[p[3]] & TY_EMPTY)
        a_cbz(&j->a, 1, use_box(j, p[3]), bail(j));
    def_copy(j, p[1], p[3]);
}

/**
 * Compile GETPIN, PUTPIN, LENPIN and CHARPIN.
 * @param j (Jit*)
 * @return (void)
 */
void emit_pinned(Jit* j) {
    if (j->i.op == JOP_LENPIN) {
        pinned_length(j);
        return;
    }
    Asm* a       = &j->a;
    const u16* p = j->i.p;
    if (j->i.op == JOP_CHARPIN) {
        emit_pinned_character(j, (JitIntrinsic)j->i.x, p[4], p[5]);
        return;
    }
    if (j->i.x == FB_ELEM_STRING) {
        emit_pinned_character(j, JI_CHAR_AT, p[3], p[4]);
        return;
    }
    bool put  = j->i.op == JOP_PUTPIN;
    u32 k_reg = p[put ? 2 : 3], o_reg = p[put ? 1 : 2];
    if (jflow_elem_any(j->i.x, j->t[o_reg], j->t[k_reg]) || (put && !(j->t[p[3]] & TY_NUMBER))) {
        call_helper(j, (Call){.fn = (void*)jh_get_elem, .res = RES_VALUE});
        if (!put)
            def_box(j, p[1], new_g(j));
        return;
    }
    u32 k = use_int(j, k_reg), at = use_box(j, p[4]), n = use_box(j, p[5]);
    u32 v     = put ? use_typed_value(j, j->i.x - 1u, p[3]) : 0;
    u32 dst   = put || j->i.x ? 0 : new_g(j);
    Label out = bail(j);
    a_cmp(a, 0, k, n);
    a_bcc(a, CC_HS, out);
    if (put)
        emit_typed_store(j, j->i.x - 1u, at, k, v);
    else if (j->i.x)
        emit_typed_load(j, j->i.x - 1u, at, k);
    else {
        a_ldrx(a, 3, dst, at, k);
        a_cbz(a, 1, dst, out);
        def_box(j, p[1], dst);
    }
}
