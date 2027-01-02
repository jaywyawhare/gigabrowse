#ifndef JIT_ASM_BASE_H
#define JIT_ASM_BASE_H
#include "base.h"

typedef enum {
    CC_EQ,
    CC_NE,
    CC_HS,
    CC_LO,
    CC_MI,
    CC_PL,
    CC_VS,
    CC_VC,
    CC_HI,
    CC_LS,
    CC_GE,
    CC_LT,
    CC_GT,
    CC_LE
} Cond;

enum { XZR = 31, SP = 31 };

typedef u32 Label;

typedef struct Fixup {
    u32 at;
    Label to;
    u8 kind;
} Fixup;
#endif
