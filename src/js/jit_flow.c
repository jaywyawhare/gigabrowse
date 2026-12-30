#include "jit_flow.h"

#define UNITS(f)                                                                                   \
    (u8)(1 + FMT(f, 0) + FMT(f, 1) + FMT(f, 2) + FMT(f, 3) + FMT(f, 4) + FMT(f, 5) + FMT(f, 6))
#define AT(f, i) ((f "\0\0\0\0\0\0")[i])
#define FMT(f, i) (AT(f, i) == 0 || AT(f, i) == 'x' ? 0 : AT(f, i) == 'j' ? 2 : 1)
#define LEN(n, f) [OP_##n] = UNITS(f),
const u8 jit_ins_len[256] = {OPS(LEN)[JOP_INLINE] = 6, [JOP_ENVOF] = 3,   [JOP_PIN] = 5,
                             [JOP_GETPIN] = 6,         [JOP_PUTPIN] = 6,  [JOP_LENPIN] = 4,
                             [JOP_HOIST] = 3,          [JOP_HOISTED] = 4, [JOP_ROUND] = 3,
                             [JOP_CHARPIN] = 7};

#define JUMPS(n, f) [OP_##n] = HAS_J(f),
#define HAS_J(f) (AT(f, 0) == 'j' || AT(f, 1) == 'j' || AT(f, 2) == 'j' || AT(f, 3) == 'j')
static const bool has_jump[256] = {OPS(JUMPS)[JOP_INLINE] = true};

static const char* const roles[256] = {
    [OP_NOP]          = "",
    [OP_MOVE]         = "wr",
    [OP_LOADK]        = "w-",
    [OP_LOADI]        = "w-",
    [OP_LOADV]        = "w-",
    [OP_FILLUNDEF]    = "*",
    [OP_CHECKTDZ]     = "r-",
    [OP_NEWENV]       = "we-",
    [OP_GETENV]       = "wr-",
    [OP_GETENVC]      = "wr--",
    [OP_PUTENV]       = "r-r",
    [OP_PUTENVC]      = "r-r-",
    [OP_GETGLOBAL]    = "w-",
    [OP_PUTGLOBAL]    = "r-",
    [OP_GETFIELD]     = "wr-",
    [OP_GETFIELD1]    = "wr-",
    [OP_GETFIELD2]    = "wr-",
    [OP_GETMETH]      = "*",
    [OP_GETMETH1]     = "*",
    [OP_GETMETH2]     = "*",
    [OP_GETMETH3]     = "*",
    [OP_GETLEN]       = "wr-",
    [OP_PUTFIELD]     = "rr-",
    [OP_PUTFIELD1]    = "rr-",
    [OP_PUTFIELD2]    = "rr-",
    [OP_INITFIELD]    = "rr-",
    [OP_GETELEM]      = "wrr",
    [OP_PUTELEM]      = "rrr",
    [OP_GETPRIV]      = "wrr-",
    [OP_PUTPRIV]      = "rrr-",
    [OP_DEFPRIV]      = "rrr-",
    [OP_ADD]          = "wrr",
    [OP_SUB]          = "wrr",
    [OP_MUL]          = "wrr",
    [OP_DIV]          = "wrr",
    [OP_MOD]          = "wrr",
    [OP_BAND]         = "wrr",
    [OP_BOR]          = "wrr",
    [OP_BXOR]         = "wrr",
    [OP_SHL]          = "wrr",
    [OP_SHR]          = "wrr",
    [OP_USHR]         = "wrr",
    [OP_LT]           = "wrr",
    [OP_LE]           = "wrr",
    [OP_GT]           = "wrr",
    [OP_GE]           = "wrr",
    [OP_EQ]           = "wrr",
    [OP_NE]           = "wrr",
    [OP_SEQ]          = "wrr",
    [OP_SNE]          = "wrr",
    [OP_INSTANCEOF]   = "wrr",
    [OP_ADDI]         = "wr-",
    [OP_SUBI]         = "wr-",
    [OP_BANDI]        = "wr-",
    [OP_SHLI]         = "wr-",
    [OP_SHRI]         = "wr-",
    [OP_USHRI]        = "wr-",
    [OP_MULI]         = "wr-",
    [OP_BORI]         = "wr-",
    [OP_NEG]          = "wr",
    [OP_NOT]          = "wr",
    [OP_BNOT]         = "wr",
    [OP_INC]          = "wr",
    [OP_DEC]          = "wr",
    [OP_TONUMERIC]    = "wr",
    [OP_JMP]          = "--",
    [OP_LOOP]         = "",
    [OP_JT]           = "r--",
    [OP_JF]           = "r--",
    [OP_JNULLISH]     = "r--",
    [OP_JNNULLISH]    = "r--",
    [OP_JUNDEF]       = "r--",
    [OP_JNUNDEF]      = "r--",
    [OP_JEMPTY]       = "r--",
    [OP_JLT]          = "rr--",
    [OP_JLE]          = "rr--",
    [OP_JGT]          = "rr--",
    [OP_JGE]          = "rr--",
    [OP_JNLT]         = "rr--",
    [OP_JNLE]         = "rr--",
    [OP_JNGT]         = "rr--",
    [OP_JNGE]         = "rr--",
    [OP_JEQ]          = "rr--",
    [OP_JNE]          = "rr--",
    [OP_JSEQ]         = "rr--",
    [OP_JSNE]         = "rr--",
    [OP_JLTI]         = "r---",
    [OP_JLEI]         = "r---",
    [OP_JGTI]         = "r---",
    [OP_JGEI]         = "r---",
    [OP_JNLTI]        = "r---",
    [OP_JNLEI]        = "r---",
    [OP_JNGTI]        = "r---",
    [OP_JNGEI]        = "r---",
    [OP_JSEQI]        = "r---",
    [OP_JSNEI]        = "r---",
    [OP_JSEQV]        = "r---",
    [OP_JSNEV]        = "r---",
    [OP_CALL]         = "*",
    [OP_NEW]          = "*",
    [OP_RET]          = "r",
    [OP_RETU]         = "",
    [OP_CLOSURE]      = "we-",
    [OP_NEWOBJ]       = "w-",
    [OP_NEWARR]       = "w-",
    [OP_ARRPUSH]      = "rr",
    [OP_GETITER]      = "*",
    [OP_FORNEXT]      = "*",
    [OP_ITERCLOSE]    = "*",
    [OP_THIS]         = "w",
    [OP_NEWTARGET]    = "w",
    [OP_CALLEE]       = "w",
    [OP_HOME]         = "w",
    [OP_FNENV]        = "w",
    [OP_CATCH]        = "w",
    [OP_COPYENV]      = "*",
    [OP_INITELEM]     = "rrr",
    [OP_SUPERBASE]    = "wr",
    [OP_SUPERCTOR]    = "wr",
    [OP_GETSUPER]     = "wrrr",
    [OP_PUTSUPER]     = "rrrr",
    [OP_DELELEM]      = "wrr",
    [OP_SETPROTO]     = "rr",
    [OP_COPYPROPS]    = "*",
    [OP_JOIN]         = "*",
    [OP_PRIVIN]       = "wrr",
    [OP_IN]           = "wrr",
    [OP_CHECKOBJ]     = "r",
    [OP_EXP]          = "wrr",
    [OP_PLUS]         = "wr",
    [OP_TOSTR]        = "wr",
    [OP_TOKEY]        = "wre",
    [OP_TYPEOF]       = "wr",
    [OP_REQOBJ]       = "r-",
    [OP_GLOBALTHIS]   = "w",
    [OP_GETIMPORT]    = "w--",
    [OP_THROWCONST]   = "-",
    [OP_THROW]        = "r",
    [OP_THROWERR]     = "--",
    [OP_RUNFIELDS]    = "rr",
    [OP_ARRHOLE]      = "r",
    [OP_ARRSPREAD]    = "rr",
    [OP_REGEXP]       = "w-",
    [OP_TEMPLATE]     = "w-",
    [OP_ARGS]         = "*",
    [OP_REST]         = "w-",
    [OP_ITERSTEP]     = "*",
    [OP_ITERREST]     = "*",
    [OP_FORIN]        = "wr",
    [OP_FORINNEXT]    = "*",
    [OP_ASYNCNEXT]    = "*",
    [OP_ITERDONE]     = "wr",
    [OP_ITERRET]      = "wr",
    [OP_RETD]         = "rr",
    [JOP_INLINE]      = "r---",
    [JOP_ENVOF]       = "wr",
    [JOP_PIN]         = "rww-",
    [JOP_GETPIN]      = "wrrrr",
    [JOP_PUTPIN]      = "rrrrr",
    [JOP_LENPIN]      = "wrr",
    [JOP_HOIST]       = "w-",
    [JOP_HOISTED]     = "wrr",
    [JOP_ROUND]       = "wr",
    [OP_CALLSPREAD]   = "*",
    [OP_NEWSPREAD]    = "*",
    [OP_TYPEOFGLOBAL] = "w-",
    [JOP_CHARPIN]     = "wrrrrr",
};

/**
 * Tell whether the compiler has code for an instruction.
 * @param op (u8)
 * @return (bool)
 */
bool jflow_known(u8 op) { return roles[op] != NULL; }

/**
 * Tell whether control never goes on to the next instruction.
 * @param op (u8)
 * @return (bool)
 */
bool jflow_ends(u8 op) {
    return op == OP_JMP || op == OP_RET || op == OP_RETU || op == OP_RETD || op == OP_THROW ||
           op == OP_THROWCONST || op == OP_THROWERR;
}

/**
 * Find where an instruction may jump: 0 nowhere, 1 perhaps to *target, 2 always.
 * @param i (JitIns)
 * @param target (u32*)
 * @return (i32)
 */
i32 jflow_jump(JitIns i, u32* target) {
    if (!has_jump[i.op])
        return 0;
    const u16* j = i.p + i.len - 2;
    *target      = i.pc + (u32)(j[0] | (u32)j[1] << 16);
    return i.op == OP_JMP ? 2 : 1;
}

/**
 * Tell whether a call reads the register behind its function: `this`, or new.target.
 * @param i (JitIns)
 * @return (bool)
 */
static bool reads_this(JitIns i) { return i.op == OP_CALL || i.op == OP_CALLSPREAD || i.x; }

/**
 * Work out the registers of the instructions whose format does not tell.
 * @param i (JitIns)
 * @param r (JitRegs*)
 * @return (void)
 */
static void special_regs(JitIns i, JitRegs* r) {
    u32 a = i.p[1], b = i.len > 2 ? i.p[2] : 0;
    switch (i.op) {
    case OP_GETMETH:
    case OP_GETMETH1:
    case OP_GETMETH2:
    case OP_GETMETH3:
    case OP_GETITER:
        r->reads[r->nreads++]   = b;
        r->writes[r->nwrites++] = a;
        r->writes[r->nwrites++] = a + 1;
        return;
    case OP_CALL:
    case OP_NEW:
        r->reads[r->nreads++] = b;
        if (reads_this(i))
            r->reads[r->nreads++] = b + 1;
        r->range                = b + 2;
        r->nrange               = i.p[3];
        r->clobber              = b;
        r->writes[r->nwrites++] = a;
        return;
    case OP_FORNEXT:
        r->reads[r->nreads++]   = b;
        r->reads[r->nreads++]   = b + 1;
        r->reads[r->nreads++]   = a;
        r->writes[r->nwrites++] = b + 1;
        r->writes[r->nwrites++] = a;
        return;
    case OP_FORINNEXT:
        r->reads[r->nreads++]   = b;
        r->reads[r->nreads++]   = a;
        r->writes[r->nwrites++] = a;
        return;
    case OP_ITERCLOSE:
        r->reads[r->nreads++] = a;
        r->reads[r->nreads++] = a + 1;
        return;
    case OP_ITERSTEP:
    case OP_ITERREST:
        r->range                = b;
        r->nrange               = 3;
        r->writes[r->nwrites++] = a;
        r->writes[r->nwrites++] = b + 1;
        r->writes[r->nwrites++] = b + 2;
        return;
    case OP_ASYNCNEXT:
        r->range                = b;
        r->nrange               = 2;
        r->writes[r->nwrites++] = a;
        return;
    case OP_COPYENV:
        r->reads[r->nreads++]   = a;
        r->writes[r->nwrites++] = a;
        return;
    case OP_COPYPROPS:
        r->reads[r->nreads++] = a;
        r->reads[r->nreads++] = b;
        r->range              = i.p[3];
        r->nrange             = i.p[4];
        return;
    case OP_JOIN:
        r->range                = b;
        r->nrange               = i.p[3];
        r->writes[r->nwrites++] = a;
        return;
    case OP_ARGS:
        if (i.p[3] != 0xFFFF)
            r->reads[r->nreads++] = b;
        r->writes[r->nwrites++] = a;
        return;
    case OP_CALLSPREAD:
    case OP_NEWSPREAD:
        r->reads[r->nreads++] = b;
        if (reads_this(i))
            r->reads[r->nreads++] = b + 1;
        r->reads[r->nreads++]   = b + 2;
        r->clobber              = b;
        r->writes[r->nwrites++] = a;
        return;
    default:
        return;
    }
}

/**
 * List the registers an instruction reads and writes.
 * @param i (JitIns)
 * @param r (JitRegs*)
 * @return (void)
 */
void jflow_regs(JitIns i, JitRegs* r) {
    *r             = (JitRegs){.clobber = UINT32_MAX};
    const char* fm = roles[i.op];
    if (!fm) {
        r->all = true;
        return;
    }
    if (*fm == '*') {
        special_regs(i, r);
        return;
    }
    for (u32 k = 0; fm[k]; k++) {
        u32 reg = i.p[k + 1];
        if (fm[k] == 'w')
            r->writes[r->nwrites++] = reg;
        else if (fm[k] == 'r' || (fm[k] == 'e' && reg != 0xFFFF))
            r->reads[r->nreads++] = reg;
    }
}

/**
 * Tell whether an instruction has an inline cache that every run fills, and it is empty.
 * @param i (JitIns)
 * @return (bool)
 */
static bool cache_empty(JitIns i) {
    switch (i.op) {
    case OP_GETGLOBAL:
        return i.c->ics[(u32)i.x << 16 | i.p[2]].kind == IC_NONE;
    case OP_GETFIELD:
    case OP_GETMETH:
        return i.c->ics[(u32)i.x << 16 | i.p[3]].kind == IC_NONE;
    default:
        return false;
    }
}

/**
 * Tell whether the loop at pc has not run yet: then nothing is known about what it uses.
 * @param f (const JitFlow*)
 * @param pc (u32)
 * @return (bool)
 */
bool jflow_unseen(const JitFlow* f, u32 pc) {
    u32 target;
    if (!pc || f->c->jit_tries >= JIT_UNSEEN || jit_threshold == 1 || jit_ins(f, pc).op != OP_LOOP)
        return false;
    for (JitIns i = jit_ins(f, pc); !jflow_jump(i, &target) && !jflow_ends(i.op);
         i        = jit_ins(f, i.pc + i.len))
        if (cache_empty(i))
            return true;
    return false;
}

/**
 * Mark a block start.
 * @param f (JitFlow*)
 * @param pc (u32)
 * @return (void)
 */
static void leader(JitFlow* f, u32 pc) {
    if (pc < f->nbc)
        f->block_at[pc] = 1;
}

/**
 * Tell whether an instruction prepares the loop that follows.
 * @param i (JitIns)
 * @return (bool)
 */
static bool is_pin(JitIns i) { return i.op == JOP_PIN || i.op == JOP_HOIST; }

/**
 * Cut the bytecode into blocks and note loops and the places the interpreter enters.
 * @param f (JitFlow*)
 * @return (void)
 */
static void find_blocks(JitFlow* f) {
    u32 target;
    bool pins = false;
    leader(f, 0);
    for (u32 i = 0; i < f->c->nhandlers; i++)
        leader(f, f->handlers[i].target);
    for (u32 pc = 0; pc < f->nbc;) {
        JitIns i = jit_ins(f, pc);
        if (is_pin(i) && !pins)
            leader(f, pc);
        pins          = is_pin(i);
        f->ins_at[pc] = f->nins++;
        pc += i.len;
        if (jflow_jump(i, &target)) {
            leader(f, target);
            leader(f, pc);
        } else if (jflow_ends(i.op) || !jflow_known(i.op) || (f->origin && f->origin[i.pc].cold))
            leader(f, pc);
    }
    for (u32 pc = 0; pc < f->nbc; pc++)
        f->nblocks += f->block_at[pc];
    f->blocks = xcalloc(f->nblocks, sizeof(JitBlock));
    u32 n     = 0;
    for (u32 pc = 0; pc < f->nbc; pc++)
        if (f->block_at[pc]) {
            f->blocks[n].start = pc;
            f->blocks[n].cold  = f->origin && f->origin[pc].cold;
            if (n)
                f->blocks[n - 1].end = pc;
            f->block_at[pc] = ++n;
        }
    f->blocks[n - 1].end = f->nbc;
}

/**
 * Return the block that starts at pc.
 * @param f (const JitFlow*)
 * @param pc (u32)
 * @return (JitBlock*)
 */
static JitBlock* block(const JitFlow* f, u32 pc) { return &f->blocks[f->block_at[pc] - 1]; }

/**
 * Tell whether compiled code goes back to the interpreter after an instruction that it knows: a
 * call in a loop with pins may have changed anything.
 * @param f (const JitFlow*)
 * @param i (JitIns)
 * @return (bool)
 */
static bool leaves(const JitFlow* f, JitIns i) { return i.calm && f->origin[i.pc].cold; }

/**
 * Count the ways into each block and find the ends of loops.
 * @param f (JitFlow*)
 * @return (void)
 */
static void link_blocks(JitFlow* f) {
    bool pins             = false;
    block(f, 0)->external = true;
    for (u32 i = 0; i < f->c->nhandlers; i++)
        block(f, f->handlers[i].target)->external = true;
    for (u32 pc = 0; pc < f->nbc;) {
        JitIns i   = jit_ins(f, pc);
        u32 next   = pc + i.len, target;
        bool left  = !jflow_known(i.op);
        bool jumps = jflow_jump(i, &target);
        if (jumps && left)
            block(f, target)->external = true;
        else if (jumps) {
            JitBlock* t = block(f, target);
            t->njumps++;
            if (target <= pc)
                t->loop_end = MAX(t->loop_end, next);
        }
        if ((i.op == OP_LOOP || i.op == JOP_ROUND || is_pin(i)) && !pins && f->block_at[pc])
            block(f, pc)->external = true;
        pins = is_pin(i);
        if (next < f->nbc && f->block_at[next] && !jflow_ends(i.op) && !leaves(f, i)) {
            if (left)
                block(f, next)->external = true;
            else
                block(f, next)->njumps++;
        }
        pc = next;
    }
}

/**
 * Add the registers of one set to another; true if that changed it.
 * @param to (u64*)
 * @param from (const u64*)
 * @param n (u32)
 * @return (bool)
 */
static bool add_set(u64* to, const u64* from, u32 n) {
    u64 fresh = 0;
    for (u32 i = 0; i < n; i++) {
        fresh |= from[i] & ~to[i];
        to[i] |= from[i];
    }
    return fresh != 0;
}

/**
 * Compute what is live before an instruction from what is live after it.
 * @param f (const JitFlow*)
 * @param i (JitIns)
 * @param in (u64*)
 * @param out (const u64*)
 * @return (bool)
 */
static bool live_before(const JitFlow* f, JitIns i, u64* in, const u64* out) {
    u64 s[(JIT_MAX_REGS + 63) / 64 + 1];
    JitRegs r;
    jflow_regs(i, &r);
    if (r.all)
        memset(s, 0xFF, sizeof s);
    else {
        memcpy(s, out, f->words * 8);
        for (u32 k = r.clobber; k < f->nwindow; k++)
            s[k / 64] &= ~((u64)1 << (k % 64));
        for (u32 k = 0; k < r.nwrites; k++)
            s[r.writes[k] / 64] &= ~((u64)1 << (r.writes[k] % 64));
        for (u32 k = 0; k < r.nreads; k++)
            s[r.reads[k] / 64] |= (u64)1 << (r.reads[k] % 64);
        for (u32 k = r.range; k < r.range + r.nrange; k++)
            s[k / 64] |= (u64)1 << (k % 64);
    }
    for (u32 h = 0; h < f->c->nhandlers; h++) {
        const Handler* ha = &f->handlers[h];
        if (i.pc >= ha->start && i.pc < ha->end)
            add_set(s, f->live_in + (size_t)f->ins_at[ha->target] * f->words, f->words);
    }
    if (i.fallback)
        add_set(s, f->live_in + (size_t)f->ins_at[i.fallback] * f->words, f->words);
    return add_set(in, s, f->words);
}

/**
 * Find the live registers at every instruction, walking backwards until nothing changes.
 * @param f (JitFlow*)
 * @return (void)
 */
static void find_live(JitFlow* f) {
    u32* pcs = xreallocarray(NULL, f->nins, 4);
    for (u32 pc = 0; pc < f->nbc; pc++)
        if (!pc || f->ins_at[pc])
            pcs[f->ins_at[pc]] = pc;
    for (bool again = true; again;) {
        again = false;
        for (u32 n = f->nins; n--;) {
            JitIns i = jit_ins(f, pcs[n]);
            u64* out = f->live_out + (size_t)n * f->words;
            u32 target;
            if (!jflow_ends(i.op) && n + 1 < f->nins)
                add_set(out, f->live_in + (size_t)(n + 1) * f->words, f->words);
            if (jflow_jump(i, &target))
                add_set(out, f->live_in + (size_t)f->ins_at[target] * f->words, f->words);
            if (live_before(f, i, f->live_in + (size_t)n * f->words, out))
                again = true;
        }
    }
    free(pcs);
}

/**
 * Return the type of a constant.
 * @param v (JSValue)
 * @return (Types)
 */
Types jflow_type_of(JSValue v) {
    if (js_is_int(v))
        return TY_INT;
    if (js_is_number(v))
        return TY_DOUBLE;
    if (js_is_cell(v))
        return vptr(v)->type == T_OBJECT   ? TY_OBJECT
               : vptr(v)->type == T_STRING ? TY_STRING
                                           : TY_CELL;
    return v == JS_UNDEFINED ? TY_UNDEF
           : v == JS_NULL    ? TY_NULL
           : js_is_bool(v)   ? TY_BOOL
           : v == JS_EMPTY   ? TY_EMPTY
                             : TY_RAW;
}

/**
 * Tell whether numbers are out of the question for an instruction.
 * @param x (u8)
 * @param a (Types)
 * @param b (Types)
 * @return (bool)
 */
bool jflow_generic(u8 x, Types a, Types b) {
    return x & FB_OTHER || !(a & TY_NUMBER) || !(b & TY_NUMBER);
}

/**
 * Choose doubles over integers: when they were seen, or an operand is known to be a number that
 * need not be an integer.
 * @param x (u8)
 * @param a (Types)
 * @param b (Types)
 * @return (bool)
 */
bool jflow_doubles(u8 x, Types a, Types b) {
    return x & FB_DOUBLE || (a & TY_DOUBLE && !(a & ~TY_NUMBER)) ||
           (b & TY_DOUBLE && !(b & ~TY_NUMBER));
}

/**
 * Tell whether an element access is left to the general path.
 * @param x (u8)
 * @param o (Types)
 * @param k (Types)
 * @return (bool)
 */
bool jflow_elem_any(u8 x, Types o, Types k) {
    return (x > 1 + JS_F64 && x != FB_ELEM_STRING) || x == 1 + JS_F16 || !(o & TY_PTR) ||
           !(k & TY_NUMBER);
}

/**
 * Type of the elements read at a place where the interpreter saw x.
 * @param x (u8)
 * @return (Types)
 */
Types jflow_elem_type(u8 x) {
    if (!x)
        return TY_VALUE;
    if (x == FB_ELEM_STRING)
        return TY_STRING;
    return x - 1 <= JS_I32 ? TY_INT : TY_NUMBER;
}

/**
 * Return which function a CALL performs in place, JI_NONE when it is an ordinary call.
 * @param i (JitIns)
 * @return (JitIntrinsic)
 */
JitIntrinsic jflow_intrinsic(JitIns i) {
    if (i.op != OP_CALL || i.x >= JI_COUNT)
        return JI_NONE;
    u32 argc = i.p[3], want = i.x == JI_MAX || i.x == JI_MIN || i.x == JI_IMUL ? 2 : 1;
    if (!i.x || argc == want || (argc > want && i.x < JI_MAX))
        return (JitIntrinsic)i.x;
    return JI_NATIVE;
}

/**
 * Type of what an intrinsic returns; TY_VALUE for an ordinary call.
 * @param id (JitIntrinsic)
 * @return (Types)
 */
Types jflow_intrinsic_type(JitIntrinsic id) {
    switch (id) {
    case JI_IMUL:
    case JI_CHAR_CODE_AT:
        return TY_INT;
    case JI_CHAR_AT:
        return TY_STRING;
    case JI_CHAR_CODE_ANY:
    case JI_PUSH:
        return TY_NUMBER;
    case JI_SQRT:
    case JI_ABS:
    case JI_FLOOR:
    case JI_CEIL:
    case JI_TRUNC:
    case JI_MAX:
    case JI_MIN:
        return TY_NUMBER;
    default:
        return TY_VALUE;
    }
}

/**
 * Types after an arithmetic instruction with two operands; b is NULL for an immediate one.
 * @param i (JitIns)
 * @param a (Types*)
 * @param b (Types*)
 * @return (Types)
 */
static Types step_arith(JitIns i, Types* a, Types* b) {
    Types imm = TY_INT;
    if (!b)
        b = &imm;
    if (jflow_generic(i.x, *a, *b))
        return i.op == OP_ADD || i.op == OP_ADDI ? TY_NUMBER | TY_STRING | TY_CELL
                                                 : TY_NUMBER | TY_CELL;
    if (jflow_doubles(i.x, *a, *b) || i.op == OP_DIV) {
        *a &= TY_NUMBER;
        *b &= TY_NUMBER;
        return TY_NUMBER;
    }
    *a &= TY_INT;
    *b &= TY_INT;
    return TY_INT;
}

/**
 * Types after a bitwise instruction.
 * @param i (JitIns)
 * @param a (Types*)
 * @param b (Types*)
 * @return (Types)
 */
static Types step_bits(JitIns i, Types* a, Types* b) {
    Types imm = TY_INT;
    if (!b)
        b = &imm;
    if (jflow_generic(i.x, *a, *b))
        return TY_NUMBER | TY_CELL;
    *a &= TY_NUMBER;
    *b &= TY_NUMBER;
    return (i.op == OP_USHR || i.op == OP_USHRI) && i.x & FB_DOUBLE ? TY_NUMBER : TY_INT;
}

/**
 * Types after a comparison: both sides were numbers of the kind it is compiled for.
 * @param i (JitIns)
 * @param a (Types*)
 * @param b (Types*)
 * @return (void)
 */
static void step_compare(JitIns i, Types* a, Types* b) {
    Types imm = TY_INT;
    if (!b)
        b = &imm;
    if (jflow_generic(i.x, *a, *b))
        return;
    Types want = jflow_doubles(i.x, *a, *b) ? TY_NUMBER : TY_INT;
    *a &= want;
    *b &= want;
}

/**
 * Types after a read or write of an element.
 * @param i (JitIns)
 * @param o (Types*)
 * @param k (Types*)
 * @return (Types)
 */
static Types step_elem(JitIns i, Types* o, Types* k) {
    if (jflow_elem_any(i.x, *o, *k))
        return TY_VALUE;
    *o &= TY_PTR;
    *k &= *k & ~TY_NUMBER ? TY_INT : TY_NUMBER;
    return jflow_elem_type(i.x);
}

/**
 * Return the value of a global constant that GETGLOBAL reads, or 0 when it is none or not yet
 * initialized.
 * @param i (JitIns)
 * @return (JSValue)
 */
JSValue jflow_constant(JitIns i) {
    const IC* ic = &i.c->ics[(u32)i.x << 16 | i.p[2]];
    return i.op == OP_GETGLOBAL && ic->kind == IC_BOX && ic->box->h.flags & 1 ? ic->box->v : 0;
}

static const Types fixed_result[256] = {
    [OP_LOADI] = TY_INT,       [JOP_LENPIN] = TY_INT,   [OP_NEWENV] = TY_RAW,
    [OP_COPYENV] = TY_RAW,     [JOP_ENVOF] = TY_RAW,    [JOP_HOIST] = TY_ANY,
    [JOP_ROUND] = TY_RAW,      [OP_FNENV] = TY_RAW,     [OP_FORIN] = TY_RAW,
    [OP_GETENV] = TY_ANY,      [OP_THIS] = TY_ANY,      [OP_HOME] = TY_ANY,
    [OP_CATCH] = TY_ANY,       [OP_NEWTARGET] = TY_ANY, [OP_ITERRET] = TY_ANY,
    [OP_NOT] = TY_BOOL,        [OP_LT] = TY_BOOL,       [OP_LE] = TY_BOOL,
    [OP_GT] = TY_BOOL,         [OP_GE] = TY_BOOL,       [OP_EQ] = TY_BOOL,
    [OP_NE] = TY_BOOL,         [OP_SEQ] = TY_BOOL,      [OP_SNE] = TY_BOOL,
    [OP_INSTANCEOF] = TY_BOOL, [OP_IN] = TY_BOOL,       [OP_PRIVIN] = TY_BOOL,
    [OP_DELELEM] = TY_BOOL,    [OP_ITERDONE] = TY_BOOL, [OP_JOIN] = TY_STRING,
    [OP_TYPEOF] = TY_STRING,   [OP_PLUS] = TY_NUMBER,   [OP_CLOSURE] = TY_OBJECT,
    [OP_NEWOBJ] = TY_OBJECT,   [OP_NEWARR] = TY_OBJECT, [OP_REST] = TY_OBJECT,
    [OP_ARGS] = TY_OBJECT,     [OP_REGEXP] = TY_OBJECT, [OP_CALLEE] = TY_OBJECT,
};

/**
 * Types of what the instructions that only produce a value produce.
 * @param i (JitIns)
 * @param t (const Types*)
 * @return (Types)
 */
static Types result_type(JitIns i, const Types* t) {
    switch (i.op) {
    case OP_MOVE:
    case JOP_HOISTED:
        return t[i.p[2]];
    case OP_LOADK:
        return jflow_type_of(i.c->consts[(u32)i.x << 16 | i.p[2]]);
    case OP_LOADV:
        return jflow_type_of(i.p[2]);
    case OP_GETGLOBAL: {
        JSValue v = jflow_constant(i);
        return v ? jflow_type_of(v) : TY_VALUE;
    }
    case OP_TOSTR:
        return i.x == STR_ALWAYS ? TY_STRING : TY_STRING | TY_INT;
    case OP_TONUMERIC:
        return t[i.p[2]] & ~TY_NUMBER ? TY_NUMBER | TY_CELL : t[i.p[2]];
    case OP_CALL:
        return jflow_intrinsic_type(jflow_intrinsic(i));
    case JOP_CHARPIN:
        return jflow_intrinsic_type((JitIntrinsic)i.x);
    default:
        return fixed_result[i.op] ? fixed_result[i.op] : TY_VALUE;
    }
}

/**
 * Narrow the type of an object whose shape was compared: that rules out all but cells.
 * @param t (Types*)
 * @return (void)
 */
static void step_shape(Types* t) {
    if (*t & TY_PTR)
        *t &= TY_PTR;
}

typedef enum {
    EXPECT_NOTHING,
    EXPECT_ARITH,
    EXPECT_ARITH_IMM,
    EXPECT_BITS,
    EXPECT_BITS_IMM,
    EXPECT_COMPARE,
    EXPECT_BRANCH,
    EXPECT_BRANCH_IMM,
    EXPECT_SHAPE,
    EXPECT_SHAPE_PUT
} Expect;

static const u8 expects[256] = {
    [OP_ADD]       = EXPECT_ARITH,
    [OP_SUB]       = EXPECT_ARITH,
    [OP_MUL]       = EXPECT_ARITH,
    [OP_DIV]       = EXPECT_ARITH,
    [OP_MOD]       = EXPECT_ARITH,
    [OP_ADDI]      = EXPECT_ARITH_IMM,
    [OP_SUBI]      = EXPECT_ARITH_IMM,
    [OP_MULI]      = EXPECT_ARITH_IMM,
    [OP_INC]       = EXPECT_ARITH_IMM,
    [OP_DEC]       = EXPECT_ARITH_IMM,
    [OP_NEG]       = EXPECT_ARITH_IMM,
    [OP_BAND]      = EXPECT_BITS,
    [OP_BOR]       = EXPECT_BITS,
    [OP_BXOR]      = EXPECT_BITS,
    [OP_SHL]       = EXPECT_BITS,
    [OP_SHR]       = EXPECT_BITS,
    [OP_USHR]      = EXPECT_BITS,
    [OP_BANDI]     = EXPECT_BITS_IMM,
    [OP_BORI]      = EXPECT_BITS_IMM,
    [OP_SHLI]      = EXPECT_BITS_IMM,
    [OP_SHRI]      = EXPECT_BITS_IMM,
    [OP_USHRI]     = EXPECT_BITS_IMM,
    [OP_BNOT]      = EXPECT_BITS_IMM,
    [OP_LT]        = EXPECT_COMPARE,
    [OP_LE]        = EXPECT_COMPARE,
    [OP_GT]        = EXPECT_COMPARE,
    [OP_GE]        = EXPECT_COMPARE,
    [OP_JLT]       = EXPECT_BRANCH,
    [OP_JLE]       = EXPECT_BRANCH,
    [OP_JGT]       = EXPECT_BRANCH,
    [OP_JGE]       = EXPECT_BRANCH,
    [OP_JNLT]      = EXPECT_BRANCH,
    [OP_JNLE]      = EXPECT_BRANCH,
    [OP_JNGT]      = EXPECT_BRANCH,
    [OP_JNGE]      = EXPECT_BRANCH,
    [OP_JLTI]      = EXPECT_BRANCH_IMM,
    [OP_JLEI]      = EXPECT_BRANCH_IMM,
    [OP_JGTI]      = EXPECT_BRANCH_IMM,
    [OP_JGEI]      = EXPECT_BRANCH_IMM,
    [OP_JNLTI]     = EXPECT_BRANCH_IMM,
    [OP_JNLEI]     = EXPECT_BRANCH_IMM,
    [OP_JNGTI]     = EXPECT_BRANCH_IMM,
    [OP_JNGEI]     = EXPECT_BRANCH_IMM,
    [OP_GETFIELD1] = EXPECT_SHAPE,
    [OP_GETFIELD2] = EXPECT_SHAPE,
    [OP_GETMETH1]  = EXPECT_SHAPE,
    [OP_GETMETH2]  = EXPECT_SHAPE,
    [OP_GETMETH3]  = EXPECT_SHAPE,
    [OP_PUTFIELD1] = EXPECT_SHAPE_PUT,
    [OP_PUTFIELD2] = EXPECT_SHAPE_PUT,
};

/**
 * Apply what an instruction establishes about its operands; the result type when that depends on
 * it, else 0.
 * @param i (JitIns)
 * @param t (Types*)
 * @return (Types)
 */
static Types step_operands(JitIns i, Types* t) {
    switch ((Expect)expects[i.op]) {
    case EXPECT_ARITH:
        return step_arith(i, &t[i.p[2]], &t[i.p[3]]);
    case EXPECT_ARITH_IMM:
        return step_arith(i, &t[i.p[2]], NULL);
    case EXPECT_BITS:
        return step_bits(i, &t[i.p[2]], &t[i.p[3]]);
    case EXPECT_BITS_IMM:
        return step_bits(i, &t[i.p[2]], NULL);
    case EXPECT_COMPARE:
        step_compare(i, &t[i.p[2]], &t[i.p[3]]);
        return 0;
    case EXPECT_BRANCH:
        step_compare(i, &t[i.p[1]], &t[i.p[2]]);
        return 0;
    case EXPECT_BRANCH_IMM:
        step_compare(i, &t[i.p[1]], NULL);
        return 0;
    case EXPECT_SHAPE:
        step_shape(&t[i.p[2]]);
        return 0;
    case EXPECT_SHAPE_PUT:
        step_shape(&t[i.p[1]]);
        return 0;
    case EXPECT_NOTHING:
        break;
    }
    if (i.op == OP_GETELEM || i.op == JOP_GETPIN)
        return step_elem(i, &t[i.p[2]], &t[i.p[3]]);
    if (i.op == OP_PUTELEM || i.op == JOP_PUTPIN)
        step_elem(i, &t[i.p[1]], &t[i.p[2]]);
    if (i.op == JOP_HOISTED && i.x)
        t[i.p[2]] &= (Types)~TY_EMPTY;
    if (i.op == JOP_LENPIN)
        t[i.p[3]] = TY_INT;
    if (i.op == OP_CHECKTDZ)
        t[i.p[1]] &= (Types)~TY_EMPTY;
    return 0;
}

/**
 * Turn the types before an instruction into those after it.
 * @param f (const JitFlow*)
 * @param i (JitIns)
 * @param t (Types*)
 * @return (void)
 */
void jflow_step(const JitFlow* f, JitIns i, Types* t) {
    JitRegs r;
    jflow_regs(i, &r);
    if (r.all) {
        for (u32 k = 0; k < f->nregs; k++)
            t[k] = TY_ANY;
        return;
    }
    if (i.op == OP_FILLUNDEF) {
        for (u32 k = 0; k < i.p[2]; k++)
            t[i.p[1] + k] = TY_UNDEF;
        return;
    }
    Types res = step_operands(i, t);
    if (!res)
        res = result_type(i, t);
    for (u32 k = r.clobber; k < f->nwindow; k++)
        t[k] = TY_ANY;
    switch (i.op) {
    case OP_GETMETH:
    case OP_GETMETH1:
    case OP_GETMETH2:
    case OP_GETMETH3: {
        Types self    = t[i.p[2]];
        t[i.p[1]]     = TY_VALUE;
        t[i.p[1] + 1] = self;
        return;
    }
    case JOP_PIN:
        t[i.p[2]] = i.x == PIN_LENGTH ? TY_INT | TY_EMPTY : TY_RAW;
        t[i.p[3]] = TY_RAW;
        return;
    case OP_GETITER:
        t[i.p[1]]     = TY_VALUE;
        t[i.p[1] + 1] = TY_ANY;
        return;
    case OP_FORNEXT:
        t[i.p[2] + 1] = TY_ANY;
        t[i.p[1]] |= TY_VALUE;
        return;
    case OP_FORINNEXT:
        t[i.p[1]] |= TY_VALUE;
        return;
    case OP_ITERSTEP:
    case OP_ITERREST:
        t[i.p[2] + 1] = t[i.p[2] + 2] = TY_ANY;
        t[i.p[1]]                     = TY_VALUE;
        return;
    default:
        if (r.nwrites)
            t[r.writes[0]] = res;
    }
}

/**
 * Merge types into the start of a block; true if it has to be looked at again.
 * @param f (const JitFlow*)
 * @param pc (u32)
 * @param t (const Types*)
 * @return (bool)
 */
static bool merge_types(const JitFlow* f, u32 pc, const Types* t) {
    JitBlock* b  = block(f, pc);
    bool changed = !b->reached;
    b->reached   = true;
    for (u32 k = 0; k < f->nregs; k++) {
        changed |= (t[k] & ~b->types[k]) != 0;
        b->types[k] |= t[k];
    }
    return changed;
}

/**
 * Tell whether the interpreter enters at pc because of a loop, whose types compiled code knows.
 * @param f (const JitFlow*)
 * @param pc (u32)
 * @return (bool)
 */
static bool is_loop(const JitFlow* f, u32 pc) {
    JitIns i = jit_ins(f, pc);
    return i.op == OP_LOOP || i.op == JOP_ROUND || is_pin(i);
}

/**
 * Tell whether an instruction is the first of those that go on at the same other place when they
 * fail.
 * @param f (const JitFlow*)
 * @param i (JitIns)
 * @return (bool)
 */
static bool begins_fallback(const JitFlow* f, JitIns i) {
    return i.fallback && (!i.pc || f->origin[i.pc - 1].fallback != i.fallback);
}

/**
 * Find the types at the start of every block.
 * @param f (JitFlow*)
 * @return (void)
 */
static void find_types(JitFlow* f) {
    Types t[JIT_MAX_REGS + 1];
    for (u32 k = 0; k < f->nregs; k++)
        t[k] = TY_ANY;
    for (u32 b = 0; b < f->nblocks; b++)
        if (f->blocks[b].external && (!is_loop(f, f->blocks[b].start) || !b))
            merge_types(f, f->blocks[b].start, t);
    for (bool again = true; again;) {
        again = false;
        for (u32 b = 0; b < f->nblocks; b++) {
            JitBlock* bl = &f->blocks[b];
            if (!bl->reached)
                continue;
            memcpy(t, bl->types, f->nregs * sizeof(Types));
            for (u32 pc = bl->start; pc < bl->end;) {
                JitIns i = jit_ins(f, pc);
                u32 target;
                if (begins_fallback(f, i))
                    merge_types(f, i.fallback, t);
                jflow_step(f, i, t);
                pc += i.len;
                if (!jflow_known(i.op))
                    break;
                if (jflow_jump(i, &target) && merge_types(f, target, t) && target <= bl->start)
                    again = true;
                if (pc == bl->end && pc < f->nbc && !jflow_ends(i.op) && !leaves(f, i))
                    merge_types(f, pc, t);
            }
        }
    }
}

/**
 * Give the function new bytecode, of which jumps and origins are right already.
 * @param f (JitFlow*)
 * @param bc (u16*) becomes the function's
 * @param origin (JitOrigin*) the same
 * @param n (u32) units
 * @param moved (const u32*) where each unit went
 * @return (void)
 */
void jflow_replace(JitFlow* f, u16* bc, JitOrigin* origin, u32 n, const u32* moved) {
    Handler* handlers = xcalloc(f->c->nhandlers + 1, sizeof(Handler));
    for (u32 k = 0; k < f->c->nhandlers; k++)
        handlers[k] = (Handler){moved[f->handlers[k].start], moved[f->handlers[k].end],
                                moved[f->handlers[k].target]};
    if (f->origin) {
        free((void*)(uintptr_t)f->bc);
        free((void*)(uintptr_t)f->handlers);
        free(f->origin);
    } else {
        f->codes    = xcalloc(1, sizeof(FnCode*));
        f->codes[0] = f->c;
    }
    f->bc       = bc;
    f->nbc      = n;
    f->origin   = origin;
    f->handlers = handlers;
}

/**
 * Find blocks and live registers of the bytecode in f.
 * @param f (JitFlow*)
 * @return (void)
 */
static void find_lives(JitFlow* f) {
    f->words    = (f->nregs + 63) / 64;
    f->block_at = xcalloc(f->nbc + 1, 4);
    f->ins_at   = xcalloc(f->nbc + 1, 4);
    find_blocks(f);
    link_blocks(f);
    f->live_in  = xcalloc((size_t)f->nins * f->words, 8);
    f->live_out = xcalloc((size_t)f->nins * f->words, 8);
    find_live(f);
}

/**
 * Describe a function as the interpreter sees it.
 * @param c (FnCode*)
 * @return (JitFlow)
 */
static JitFlow plain_flow(FnCode* c) {
    return (JitFlow){
        .c = c, .bc = c->bc, .nbc = c->nbc, .handlers = c->handlers, .nregs = c->nregs};
}

/**
 * Find the live registers of a function's own bytecode; types stay unknown.
 * @param f (JitFlow*) to be freed with jflow_free
 * @param c (FnCode*)
 * @return (void)
 */
void jflow_lives(JitFlow* f, FnCode* c) {
    *f         = plain_flow(c);
    f->nwindow = f->nregs;
    find_lives(f);
}

/**
 * Analyse a compiled function; false when it is too large to be worth it.
 * @param f (JitFlow*)
 * @param c (FnCode*)
 * @return (bool)
 */
bool jflow_build(JitFlow* f, FnCode* c) {
    *f = plain_flow(c);
    if (c->nregs > JIT_MAX_REGS || c->nbc > JIT_MAX_UNITS || !c->nregs)
        return false;
    if (c->jit_tries < JIT_INLINES)
        jinline_calls(f);
    if (c->jit_tries < jit_melts)
        jmelt_objects(f);
    f->nwindow = f->nregs;
    if (c->jit_tries < JIT_PINS)
        jpin_loops(f);
    find_lives(f);
    Types* types = xcalloc((size_t)f->nblocks * f->nregs, sizeof(Types));
    for (u32 b = 0; b < f->nblocks; b++)
        f->blocks[b].types = types + (size_t)b * f->nregs;
    find_types(f);
    return true;
}

/**
 * Free what jflow_build allocated.
 * @param f (JitFlow*)
 * @return (void)
 */
void jflow_free(JitFlow* f) {
    if (f->blocks)
        free(f->blocks[0].types);
    free(f->blocks);
    free(f->block_at);
    free(f->ins_at);
    free(f->live_in);
    free(f->live_out);
    if (f->origin) {
        free((void*)(uintptr_t)f->bc);
        free((void*)(uintptr_t)f->handlers);
        free(f->origin);
        free(f->codes);
        free(f->fns);
    }
}

/**
 * Tell whether an instruction uses a register in any way.
 * @param i (JitIns)
 * @param r (u32)
 * @return (bool)
 */
bool jflow_mentions(JitIns i, u32 r) {
    JitRegs u;
    if (!jflow_known(i.op))
        return true;
    jflow_regs(i, &u);
    bool hit = u.all || r >= u.clobber || (r >= u.range && r < u.range + u.nrange);
    for (u32 k = 0; k < u.nreads; k++)
        hit |= u.reads[k] == r;
    for (u32 k = 0; k < u.nwrites; k++)
        hit |= u.writes[k] == r;
    return hit;
}
