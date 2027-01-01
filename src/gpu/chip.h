#ifndef GPU_CHIP_H
#define GPU_CHIP_H
PRINTF_LIKE(2, 3) void chip_say(Chip* c, const char* fmt, ...);
Thing* chip_thing(Chip* c, u32 id, ThingKind kind);
Thing* chip_new_thing(Chip* c, u32 id, ThingKind kind);
bool chip_spend(Chip* c, u64 work);
void chip_alive(Chip* c);
bool chip_command(Chip* c, const GpuHead* h, const u8* data);
void chip_run_commands(Chip* c, const u8* p, u64 bytes, bool inside);
void chip_buffer_new(Chip* c, const GpuBuffer* g, const u8* data);
void chip_buffer_put(Chip* c, const GpuBuffer* g, const u8* data);
void chip_buffer_copy(Chip* c, const GpuBuffer* g, bool out);
bool chip_copy_span(Chip* c, const GpuBuffer* g, bool out, Thing** from, Thing** to, u64* at);
void chip_texture_new(Chip* c, const GpuTexture* g);
void chip_texture_put(Chip* c, const GpuRegion* g, const u8* data);
void chip_texture_read(Chip* c, const GpuRegion* g);
void chip_program_new(Chip* c, const GpuProgram* g, const char* text);
void chip_target(Chip* c, const GpuTarget* g);
void chip_clear(Chip* c, const GpuClear* g);
void chip_draw(Chip* c, const GpuDraw* g, const u8* indices);
void chip_resolve(Chip* c, const GpuCopy* g);
void chip_texture_copy(Chip* c, const GpuCopy* g);
void chip_texture_draw(Chip* c, const GpuCopy* g);
bool chip_copy_inside(Chip* c, const GpuCopy* g, Thing** from, Thing** to);
const Thing* chip_read_from(Chip* c, const GpuRegion* g);
void chip_mipmaps(Chip* c, const GpuFree* g);
u32 chip_slices(const GpuTexture* g);
bool chip_inside(const GpuTexture* g, u32 level, const u32 o[3], const u32 s[3]);
Chip* chip_open(void);
bool chip_smooth(void);
void chip_drop(Chip* c, u32 number);
void chip_perform(Chip* c, const GpuHead* h, const u8* data, const u8* next, const u8* end);
bool chip_take_room(Chip* c, const GpuRoom* m);
void chip_batch(Chip* c, const GpuRun* run);
#endif
