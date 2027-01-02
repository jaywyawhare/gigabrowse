#ifndef JIT_ASM_X86_H
#define JIT_ASM_X86_H
#include "jit_asm_base.h"

typedef enum { FLAGS_NONE, FLAGS_INT, FLAGS_FLOAT, FLAGS_MIXED, FLAGS_UNSEEN } FlagKind;

typedef struct Asm {
    VEC(u8) code;
    VEC(u32) labels;
    VEC(u8) arriving;
    VEC(Fixup) fixups;
    u8 flags;
    bool dead;
    bool unfit;
} Asm;

Label label_new(Asm* a);
void asm_bind(Asm* a, Label l);
Label label_here(Asm* a);

void a_b(Asm* a, Label l);
void a_bl(Asm* a, Label l);
void a_bcc(Asm* a, Cond c, Label l);
void a_cbz(Asm* a, u32 x, u32 r, Label l);
void a_cbnz(Asm* a, u32 x, u32 r, Label l);
void a_br(Asm* a, u32 r);
void a_blr(Asm* a, u32 r);
void a_call(Asm* a, u32 r);
void a_ret(Asm* a);
void a_adr(Asm* a, u32 d, Label l);
void a_ldr_at(Asm* a, u32 t, Label l);

void a_add(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_adds(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_sub(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_subs(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_and(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_orr(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_eor(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_lslv(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_lsrv(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_asrv(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_mul(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_sdiv(Asm* a, u32 x, u32 d, u32 n, u32 m);
void a_addi(Asm* a, u32 x, u32 d, u32 n, u32 v);
void a_addsi(Asm* a, u32 x, u32 d, u32 n, u32 v);
void a_subi(Asm* a, u32 x, u32 d, u32 n, u32 v);
void a_subsi(Asm* a, u32 x, u32 d, u32 n, u32 v);
void a_andi(Asm* a, u32 d, u32 n, u32 v, u32 t);
void a_orri(Asm* a, u32 d, u32 n, u32 v, u32 t);
void a_eori(Asm* a, u32 d, u32 n, u32 v, u32 t);
void a_lsri32(Asm* a, u32 d, u32 n, u32 s);
void a_asri32(Asm* a, u32 d, u32 n, u32 s);
void a_lsri(Asm* a, u32 d, u32 n, u32 s);
void a_lsli32(Asm* a, u32 d, u32 n, u32 s);
void a_ubfx(Asm* a, u32 d, u32 n, u32 lsb, u32 w);
void a_smull(Asm* a, u32 d, u32 n, u32 m);
void a_umull(Asm* a, u32 d, u32 n, u32 m);
void a_msub(Asm* a, u32 x, u32 d, u32 n, u32 m, u32 ra);
void a_clz32(Asm* a, u32 d, u32 n);
void a_tag_int(Asm* a, u32 d, u32 n);
void a_sxtw(Asm* a, u32 d, u32 n);
void a_mvn(Asm* a, u32 x, u32 d, u32 m);
void a_mov(Asm* a, u32 d, u32 s);
void a_movw(Asm* a, u32 d, u32 s);
void a_movz(Asm* a, u32 d, u32 imm16, u32 hw);
void a_imm(Asm* a, u32 d, u64 v);
void a_add_lsl(Asm* a, u32 d, u32 n, u32 m, u32 sh);
void a_addhi(Asm* a, u32 d, u32 n, u32 v);
void a_cmp_sxtw(Asm* a, u32 n, u32 m);
void a_csel(Asm* a, u32 x, u32 d, u32 n, u32 m, Cond c);
void a_cinc(Asm* a, u32 d, u32 n, Cond c);

void a_ldr(Asm* a, u32 size, u32 t, u32 n, u32 off);
void a_str(Asm* a, u32 size, u32 t, u32 n, u32 off);
void a_ldrx(Asm* a, u32 size, u32 t, u32 n, u32 m);
void a_strx(Asm* a, u32 size, u32 t, u32 n, u32 m);
void a_ldrsx(Asm* a, u32 size, u32 t, u32 n, u32 m);
void a_ldp(Asm* a, u32 t, u32 t2, u32 n, i32 off);
void a_stp(Asm* a, u32 t, u32 t2, u32 n, i32 off);
void a_ldrdx(Asm* a, u32 t, u32 n, u32 m);
void a_strdx(Asm* a, u32 t, u32 n, u32 m);
void a_ldrfx(Asm* a, u32 t, u32 n, u32 m);
void a_strfx(Asm* a, u32 t, u32 n, u32 m);

void a_fadd(Asm* a, u32 d, u32 n, u32 m);
void a_fsub(Asm* a, u32 d, u32 n, u32 m);
void a_fmul(Asm* a, u32 d, u32 n, u32 m);
void a_fdiv(Asm* a, u32 d, u32 n, u32 m);
void a_fmax(Asm* a, u32 d, u32 n, u32 m);
void a_fmin(Asm* a, u32 d, u32 n, u32 m);
void a_fmsub(Asm* a, u32 d, u32 n, u32 m, u32 ra);
void a_fmov(Asm* a, u32 d, u32 n);
void a_fmov_dx(Asm* a, u32 d, u32 n);
void a_fmov_xd(Asm* a, u32 d, u32 n);
void a_fneg(Asm* a, u32 d, u32 n);
void a_fabs(Asm* a, u32 d, u32 n);
void a_fsqrt(Asm* a, u32 d, u32 n);
void a_frintm(Asm* a, u32 d, u32 n);
void a_frintp(Asm* a, u32 d, u32 n);
void a_frintz(Asm* a, u32 d, u32 n);
void a_scvtf_w(Asm* a, u32 d, u32 n);
void a_scvtf_x(Asm* a, u32 d, u32 n);
void a_ucvtf_w(Asm* a, u32 d, u32 n);
void a_fcvtzs_w(Asm* a, u32 d, u32 n);
void a_fcvtzs_x(Asm* a, u32 d, u32 n);
void a_fcvtns_w(Asm* a, u32 d, u32 n);
void a_fjcvtzs(Asm* a, u32 d, u32 n);
void a_fcvt_ds(Asm* a, u32 d, u32 n);
void a_fcvt_sd(Asm* a, u32 d, u32 n);
void a_fcmp(Asm* a, u32 n, u32 m);
void a_fcmp0(Asm* a, u32 n);
void a_equality_flags(Asm* a);
void a_bool_result(Asm* a);

/**
 * Bind a label to the current position. The name is that of a function of sockets, so no symbol
 * has it.
 * @param a (Asm*)
 * @param l (Label)
 * @return (void)
 */
static inline void bind(Asm* a, Label l) { asm_bind(a, l); }

#include "jit_asm_both.h"
#endif
