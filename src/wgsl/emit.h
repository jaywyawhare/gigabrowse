#ifndef WGSL_EMIT_H
#define WGSL_EMIT_H
#include "internal.h"

#define TURNS_MAX "4000000"

typedef struct Table {
    const Num* v;
    const Type* t;
    u32 id;
} Table;

typedef struct Loop {
    const struct Loop* up;
    const Stmt* s;
    u32 id;
} Loop;

typedef struct Emit {
    WgslModule* m;
    const WgslEmitIn* in;
    Buf types, code;
    VEC(const Struct*) structs;
    VEC(Table) tables;
    const Expr* twice;
    u32 ids;
    bool cut;
    const Loop* loop;
} Emit;

extern const char wgsl_prelude[], wgsl_prelude_half[];

void em_type(Emit* e, Buf* b, const Type* t);
void em_member(Emit* e, Buf* b, const Type* t);
void em_memory(Emit* e, Buf* b, const Decl* d);
bool em_packs(const Type* t);
void em_number(Buf* b, const Type* t, Num x);
void em_value(Emit* e, Buf* b, const Type* t, const Num* v);
void em_val(Emit* e, Buf* b, const Expr* x);
void em_ref(Emit* e, Buf* b, const Expr* x);
void em_address(Emit* e, Buf* b, const Expr* x);
bool em_calls(const Expr* x);
u32 em_slot(const Emit* e, const Decl* d);
bool em_measured(const Type* t);
void em_call(Emit* e, Buf* b, const Expr* x);
void em_extent(Emit* e, Buf* b, const Expr* x);
void em_function(Emit* e, Buf* b, const Decl* d);
#endif
