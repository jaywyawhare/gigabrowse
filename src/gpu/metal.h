#ifndef GPU_METAL_H
#define GPU_METAL_H
#include "budget.h"
#include "gpu_work.h"
#include "internal.h"
#include "objc.h"
#include <stdio.h>

#define UNPAREN(...) __VA_ARGS__
#define SEND_AS(sel, R, types, o, name, ...)                                                       \
    ({                                                                                             \
        static SEL sel;                                                                            \
        if (!sel)                                                                                  \
            sel = sel_registerName(name);                                                          \
        ((R (*)(id, SEL UNPAREN types))objc_msgSend)((id)(o), sel __VA_OPT__(, ) __VA_ARGS__);     \
    })
#define SEND_NAMED(n, ...) SEND_AS(sel_##n##_, __VA_ARGS__)
#define SEND_COUNTED(n, ...) SEND_NAMED(n, __VA_ARGS__)
#define SEND(R, types, o, name, ...)                                                               \
    SEND_COUNTED(__COUNTER__, R, (, UNPAREN types), o, name, __VA_ARGS__)
#define ASK(R, o, name) SEND_COUNTED(__COUNTER__, R, (), o, name)
#define AT(array, i)                                                                               \
    SEND(id, (unsigned long), array, "objectAtIndexedSubscript:", (unsigned long)(i))

typedef unsigned long NSUInt;

typedef struct MtlOrigin {
    NSUInt x, y, z;
} MtlOrigin;

typedef struct MtlSize {
    NSUInt w, h, d;
} MtlSize;

typedef enum ThingKind {
    THING_NONE,
    THING_BUFFER,
    THING_TEXTURE,
    THING_PROGRAM,
    THING_QUERY,
    THING_VIEW,
    THING_SAMPLER,
    THING_PIPELINE
} ThingKind;

typedef struct View {
    u8 base, top;
    bool stencil;
    id texture;
} View;

typedef struct Pipeline {
    u64 hash;
    void* key;
    id state;
} Pipeline;

typedef struct Thing {
    ThingKind kind;
    id main;
    u64 used;
    u64 written;
    u64 size;
    GpuTexture t;
    VEC(View) views;
    VEC(Pipeline) pipelines;
    VEC(u32) slots;
    bool failed;
    GpuPipeline* pipeline;
    id depth;
    u32 of;
    u32 next, prev;
} Thing;

typedef struct Slice {
    id buffer;
    u64 at;
    u8* p;
} Slice;

enum { QUERY_SLOTS = 8192, FLIGHTS = 3 };

typedef struct Chip {
    id device, queue;
    IpcShm in, out;
    id out_buffer;
    VEC(Thing) things;
    Buf say;
    bool lost, slow;
    f64 most_ms;
    GpuBudget* budget;
    IpcChannel* channel;
    f64 told;
    id commands, render, blit, compute;
    u64 batch, done;
    id flights[FLIGHTS];
    u64 flight_batch[FLIGHTS];
    Slice stream;
    u64 stream_left;
    GpuTarget target;
    GpuRaster raster;
    GpuTextures textures;
    GpuBlocks blocks;
    GpuArrays arrays;
    Buf uniforms[2];
    bool target_known;
    GpuClear pending;
    bool has_pending;
    u32 dirty;
    id last_pipeline, last_depth;
    id seen;
    u32 next_slot;
    u32 slot_query, slot;
    id empty[GLSL_SHAPES][3];
    id empty_shadow[GLSL_SHAPES];
    VEC(Pipeline) samplers, depths, tools;
    id tool_library;
    const Thing* pass_pipeline;
    Buf own;
    const u8 *ahead, *ahead_end;
    VEC(Slice) checked;
    size_t next_checked;
    id checker;
    u32 sizes[3][32];
    bool sizes_new[3];
    u64 most_draw, most_submit, spent;
    Slice tally;
} Chip;

enum {
    DIRTY_RASTER   = 1,
    DIRTY_TEXTURES = 2,
    DIRTY_UNIFORMS = 4,
    DIRTY_BLOCKS   = 8,
    DIRTY_ARRAYS   = 16,
    DIRTY_ALL      = 31
};

PRINTF_LIKE(2, 3) void chip_say(Chip* c, const char* fmt, ...);
void chip_say_error(Chip* c, const char* what, id error);
Thing* chip_thing(Chip* c, u32 id, ThingKind kind);
Thing* chip_new_thing(Chip* c, u32 id, ThingKind kind);
Slice chip_stream(Chip* c, const void* p, size_t n);
Slice chip_room(Chip* c, size_t n);
void chip_alive(Chip* c);
id chip_commands(Chip* c);
id chip_blit(Chip* c);
bool chip_spend(Chip* c, u64 work);
void chip_end_encoder(Chip* c);
void chip_commit(Chip* c, bool wait);
void chip_wait_for(Chip* c, u64 batch);
id cf_text(const char* p, size_t n);
void chip_texture_new(Chip* c, const GpuTexture* g);
void chip_texture_put(Chip* c, const GpuRegion* g, const u8* data);
void chip_texture_read(Chip* c, const GpuRegion* g);
void chip_texture_copy(Chip* c, const GpuCopy* g);
void chip_mipmaps(Chip* c, const GpuFree* g);
id chip_view(Chip* c, Thing* t, u8 base, u8 top, bool stencil);
id chip_empty(Chip* c, GlslSampler s);
void chip_forget_views(Thing* t);
void chip_program_new(Chip* c, const GpuProgram* g, const char* text);
void chip_target(Chip* c, const GpuTarget* g);
void chip_clear(Chip* c, const GpuClear* g);
void chip_draw(Chip* c, const GpuDraw* g, const u8* indices);
void chip_texture_draw(Chip* c, const GpuCopy* g);
void chip_resolve(Chip* c, const GpuCopy* g);
void chip_flush_clear(Chip* c);
void chip_forget_pipeline(Pipeline* p);
id chip_compile(Chip* c, const char* text, size_t n, bool invariant, bool strict);
id chip_function(id library, const char* name);
void chip_work_command(Chip* c, const GpuHead* h, const u8* data);
#endif
