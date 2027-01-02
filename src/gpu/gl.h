#ifndef GPU_GL_H
#define GPU_GL_H
#include "budget.h"
#include "gpu_work.h"
#include "internal.h"
#include <stdio.h>

typedef void *EglDisplay, *EglConfig, *EglSurface, *EglContext;
typedef unsigned int EglBoolean;
typedef int EglInt;
typedef unsigned int GlEnum;
typedef unsigned int GlBit;
typedef int GlInt;
typedef int GlSize;
typedef unsigned int GlUint;
typedef unsigned char GlBool;
typedef float GlFloat;
typedef char GlChar;
typedef long GlSizePtr;

enum {
    EGL_NONE_                      = 0x3038,
    EGL_RED_SIZE_                  = 0x3024,
    EGL_GREEN_SIZE_                = 0x3023,
    EGL_BLUE_SIZE_                 = 0x3022,
    EGL_ALPHA_SIZE_                = 0x3021,
    EGL_SURFACE_TYPE_              = 0x3033,
    EGL_PBUFFER_BIT_               = 0x0001,
    EGL_RENDERABLE_                = 0x3040,
    EGL_OPENGL_ES3_BIT_            = 0x0040,
    EGL_WIDTH_                     = 0x3057,
    EGL_HEIGHT_                    = 0x3056,
    EGL_CONTEXT_MAJOR_             = 0x3098,
    EGL_CONTEXT_ROBUST_            = 0x30BF,
    EGL_OPENGL_ES_API_             = 0x30A0,
    EGL_PLATFORM_SURFACELESS_MESA_ = 0x31DD
};

enum {
    GL_POINTS_                    = 0,
    GL_LINES_                     = 1,
    GL_LINE_STRIP_                = 3,
    GL_TRIANGLES_                 = 4,
    GL_TRIANGLE_STRIP_            = 5,
    GL_DEPTH_BUFFER_BIT_          = 0x0100,
    GL_STENCIL_BUFFER_BIT_        = 0x0400,
    GL_COLOR_BUFFER_BIT_          = 0x4000,
    GL_NEVER_                     = 0x0200,
    GL_FRONT_                     = 0x0404,
    GL_BACK_                      = 0x0405,
    GL_OUT_OF_MEMORY_             = 0x0505,
    GL_CW_                        = 0x0900,
    GL_CCW_                       = 0x0901,
    GL_CULL_FACE_                 = 0x0B44,
    GL_DEPTH_TEST_                = 0x0B71,
    GL_STENCIL_TEST_              = 0x0B90,
    GL_DITHER_                    = 0x0BD0,
    GL_BLEND_                     = 0x0BE2,
    GL_SCISSOR_TEST_              = 0x0C11,
    GL_UNPACK_ALIGNMENT_          = 0x0CF5,
    GL_PACK_ALIGNMENT_            = 0x0D05,
    GL_TEXTURE_2D_                = 0x0DE1,
    GL_BYTE_                      = 0x1400,
    GL_UNSIGNED_BYTE_             = 0x1401,
    GL_SHORT_                     = 0x1402,
    GL_UNSIGNED_SHORT_            = 0x1403,
    GL_INT_                       = 0x1404,
    GL_UNSIGNED_INT_              = 0x1405,
    GL_FLOAT_                     = 0x1406,
    GL_HALF_FLOAT_                = 0x140B,
    GL_COLOR_                     = 0x1800,
    GL_DEPTH_                     = 0x1801,
    GL_STENCIL_                   = 0x1802,
    GL_DEPTH_COMPONENT_           = 0x1902,
    GL_RED_                       = 0x1903,
    GL_GREEN_                     = 0x1904,
    GL_BLUE_                      = 0x1905,
    GL_ALPHA_                     = 0x1906,
    GL_RGB_                       = 0x1907,
    GL_RGBA_                      = 0x1908,
    GL_NEAREST_                   = 0x2600,
    GL_LINEAR_                    = 0x2601,
    GL_NEAREST_MIPMAP_NEAREST_    = 0x2700,
    GL_TEXTURE_MAG_FILTER_        = 0x2800,
    GL_TEXTURE_MIN_FILTER_        = 0x2801,
    GL_TEXTURE_WRAP_S_            = 0x2802,
    GL_TEXTURE_WRAP_T_            = 0x2803,
    GL_REPEAT_                    = 0x2901,
    GL_POLYGON_OFFSET_FILL_       = 0x8037,
    GL_RGB10_A2_                  = 0x8059,
    GL_MAX_SAMPLES_               = 0x8D57,
    GL_RENDERER_                  = 0x1F01,
    GL_EXTENSIONS_                = 0x1F03,
    GL_MAX_DRAW_BUFFERS_          = 0x8824,
    GL_SYNC_COMMANDS_COMPLETE_    = 0x9117,
    GL_SYNC_FLUSH_                = 0x0001,
    GL_TIMEOUT_EXPIRED_           = 0x911B,
    GL_WAIT_FAILED_               = 0x911D,
    GL_RGBA8_                     = 0x8058,
    GL_TEXTURE_3D_                = 0x806F,
    GL_TEXTURE_WRAP_R_            = 0x8072,
    GL_SAMPLE_ALPHA_TO_COVERAGE_  = 0x809E,
    GL_CLAMP_TO_EDGE_             = 0x812F,
    GL_TEXTURE_MIN_LOD_           = 0x813A,
    GL_TEXTURE_MAX_LOD_           = 0x813B,
    GL_TEXTURE_BASE_LEVEL_        = 0x813C,
    GL_TEXTURE_MAX_LEVEL_         = 0x813D,
    GL_DEPTH_COMPONENT16_         = 0x81A5,
    GL_R8_                        = 0x8229,
    GL_RG8_                       = 0x822B,
    GL_R16F_                      = 0x822D,
    GL_R32F_                      = 0x822E,
    GL_RG16F_                     = 0x822F,
    GL_RG32F_                     = 0x8230,
    GL_R8I_                       = 0x8231,
    GL_R8UI_                      = 0x8232,
    GL_R16I_                      = 0x8233,
    GL_R16UI_                     = 0x8234,
    GL_R32I_                      = 0x8235,
    GL_R32UI_                     = 0x8236,
    GL_RG8I_                      = 0x8237,
    GL_RG8UI_                     = 0x8238,
    GL_RG16I_                     = 0x8239,
    GL_RG16UI_                    = 0x823A,
    GL_RG32I_                     = 0x823B,
    GL_RG32UI_                    = 0x823C,
    GL_RG_                        = 0x8227,
    GL_RG_INTEGER_                = 0x8228,
    GL_MIRRORED_REPEAT_           = 0x8370,
    GL_UNSIGNED_INT_2_10_10_10_   = 0x8368,
    GL_INT_2_10_10_10_            = 0x8D9F,
    GL_DEPTH_STENCIL_             = 0x84F9,
    GL_TEXTURE0_                  = 0x84C0,
    GL_TEXTURE_MAX_ANISOTROPY_    = 0x84FE,
    GL_TEXTURE_CUBE_MAP_          = 0x8513,
    GL_TEXTURE_CUBE_FACE_         = 0x8515,
    GL_TEXTURE_COMPARE_MODE_      = 0x884C,
    GL_TEXTURE_COMPARE_FUNC_      = 0x884D,
    GL_COMPARE_REF_TO_TEXTURE_    = 0x884E,
    GL_ARRAY_BUFFER_              = 0x8892,
    GL_ELEMENT_ARRAY_BUFFER_      = 0x8893,
    GL_QUERY_RESULT_              = 0x8866,
    GL_STREAM_DRAW_               = 0x88E0,
    GL_STATIC_DRAW_               = 0x88E4,
    GL_UNIFORM_BUFFER_            = 0x8A11,
    GL_FRAGMENT_SHADER_           = 0x8B30,
    GL_VERTEX_SHADER_             = 0x8B31,
    GL_COMPILE_STATUS_            = 0x8B81,
    GL_LINK_STATUS_               = 0x8B82,
    GL_TEXTURE_2D_ARRAY_          = 0x8C1A,
    GL_ANY_SAMPLES_PASSED_        = 0x8C2F,
    GL_RGB9_E5_                   = 0x8C3D,
    GL_R11F_G11F_B10F_            = 0x8C3A,
    GL_UNSIGNED_INT_10F_11F_11F_  = 0x8C3B,
    GL_UNSIGNED_INT_5_9_9_9_      = 0x8C3E,
    GL_SRGB8_ALPHA8_              = 0x8C43,
    GL_INTERLEAVED_ATTRIBS_       = 0x8C8C,
    GL_SEPARATE_ATTRIBS_          = 0x8C8D,
    GL_TRANSFORM_FEEDBACK_BUFFER_ = 0x8C8E,
    GL_RASTERIZER_DISCARD_        = 0x8C89,
    GL_DEPTH_ATTACHMENT_          = 0x8D00,
    GL_DEPTH_STENCIL_ATTACHMENT_  = 0x821A,
    GL_COLOR_ATTACHMENT0_         = 0x8CE0,
    GL_DEPTH_COMPONENT32F_        = 0x8CAC,
    GL_DEPTH32F_STENCIL8_         = 0x8CAD,
    GL_FLOAT_32_UNSIGNED_24_8_    = 0x8DAD,
    GL_READ_FRAMEBUFFER_          = 0x8CA8,
    GL_DRAW_FRAMEBUFFER_          = 0x8CA9,
    GL_FRAMEBUFFER_               = 0x8D40,
    GL_RENDERBUFFER_              = 0x8D41,
    GL_PRIMITIVE_RESTART_         = 0x8D69,
    GL_RGBA32UI_                  = 0x8D70,
    GL_RGBA16UI_                  = 0x8D76,
    GL_RGBA8UI_                   = 0x8D7C,
    GL_RGBA32I_                   = 0x8D82,
    GL_RGBA16I_                   = 0x8D88,
    GL_RGBA8I_                    = 0x8D8E,
    GL_RGBA_INTEGER_              = 0x8D99,
    GL_RED_INTEGER_               = 0x8D94,
    GL_RGBA8_SNORM_               = 0x8F97,
    GL_R8_SNORM_                  = 0x8F94,
    GL_RG8_SNORM_                 = 0x8F95,
    GL_RGBA16F_                   = 0x881A,
    GL_RGBA32F_                   = 0x8814,
    GL_RGB10_A2UI_                = 0x906F,
    GL_MAP_READ_BIT_              = 0x0001,
    GL_COPY_READ_BUFFER_          = 0x8F36,
    GL_COPY_WRITE_BUFFER_         = 0x8F37
};

enum { FORMAT_BGRA8 = 80, FORMAT_DEPTH_FIRST = 250, FORMAT_BOTH = 260, GL_BINDS = 2 * GLSL_BLOCKS };

typedef struct GlFormat {
    u16 mtl;
    u16 internal, format, type;
    u8 bytes;
} GlFormat;

typedef enum ThingKind {
    THING_NONE,
    THING_BUFFER,
    THING_TEXTURE,
    THING_PROGRAM,
    THING_QUERY
} ThingKind;

typedef struct Uniform {
    i32 at[2];
    u8 base, rows, cols;
    i32 size;
    GlInt loc;
    char* name;
} Uniform;

typedef struct Thing {
    ThingKind kind;
    GlUint name;
    GlUint extra;
    u64 size;
    GpuTexture t;
    f32* depth;
    Uniform* uniforms;
    u32 nuniform;
    u32 nblocks;
    GlInt draw_id;
    i32 block_slot[GL_BINDS][2];
    u8 attrib_base[GLSL_ATTRIBS];
    VEC(GlUint) queries;
    bool failed;
} Thing;

typedef struct Chip {
    EglDisplay display;
    EglSurface surface;
    EglContext context;
    IpcShm in, out;
    Buf own;
    VEC(Thing) things;
    Buf say;
    bool lost, slow;
    f64 most_ms;
    IpcChannel* channel;
    f64 told;
    GpuTarget target;
    GpuRaster raster;
    GpuTextures textures;
    GpuArrays arrays;
    GpuBlocks blocks;
    Buf uniforms[2], scratch;
    bool target_known;
    GlUint fbo, read_fbo, draw_fbo, indices;
    GlUint samplers[2 * GLSL_SAMPLERS];
    u64 most_draw, most_submit, spent;
    u32 unwaited;
} Chip;

#include "chip.h"
const GlFormat* chip_format(u32 mtl);
GlEnum chip_texture_target(const GpuTexture* g);
void chip_attach(GlEnum fb, GlEnum point, const Thing* t, u32 level, u32 z);
bool chip_bind_target(Chip* c);
void chip_query_new(Chip* c, const GpuQuery* g);
void chip_query_read(Chip* c, const GpuQuery* g);

typedef struct Gl {
    EglDisplay (*get_display)(void*);
    EglDisplay (*get_platform_display)(EglInt, void*, const EglInt*);
    EglBoolean (*initialize)(EglDisplay, EglInt*, EglInt*);
    EglBoolean (*bind_api)(EglInt);
    EglBoolean (*choose_config)(EglDisplay, const EglInt*, EglConfig*, EglInt, EglInt*);
    EglSurface (*create_pbuffer)(EglDisplay, EglConfig, const EglInt*);
    EglContext (*create_context)(EglDisplay, EglConfig, EglContext, const EglInt*);
    EglBoolean (*make_current)(EglDisplay, EglSurface, EglSurface, EglContext);
    void (*gen_textures)(GlSize, GlUint*);
    void (*delete_textures)(GlSize, const GlUint*);
    void (*bind_texture)(GlEnum, GlUint);
    void (*active_texture)(GlEnum);
    void (*tex_storage_2d)(GlEnum, GlSize, GlEnum, GlSize, GlSize);
    void (*tex_storage_3d)(GlEnum, GlSize, GlEnum, GlSize, GlSize, GlSize);
    void (*tex_sub_image_2d)(GlEnum, GlInt, GlInt, GlInt, GlSize, GlSize, GlEnum, GlEnum,
                             const void*);
    void (*tex_sub_image_3d)(GlEnum, GlInt, GlInt, GlInt, GlInt, GlSize, GlSize, GlSize, GlEnum,
                             GlEnum, const void*);
    void (*compressed_sub_2d)(GlEnum, GlInt, GlInt, GlInt, GlSize, GlSize, GlEnum, GlSize,
                              const void*);
    void (*compressed_sub_3d)(GlEnum, GlInt, GlInt, GlInt, GlInt, GlSize, GlSize, GlSize, GlEnum,
                              GlSize, const void*);
    void (*tex_parameter_i)(GlEnum, GlEnum, GlInt);
    void (*generate_mipmap)(GlEnum);
    void (*copy_image)(GlUint, GlEnum, GlInt, GlInt, GlInt, GlInt, GlUint, GlEnum, GlInt, GlInt,
                       GlInt, GlInt, GlSize, GlSize, GlSize);
    void (*gen_samplers)(GlSize, GlUint*);
    void (*bind_sampler)(GlUint, GlUint);
    void (*sampler_i)(GlUint, GlEnum, GlInt);
    void (*sampler_f)(GlUint, GlEnum, GlFloat);
    void (*gen_framebuffers)(GlSize, GlUint*);
    void (*bind_framebuffer)(GlEnum, GlUint);
    void (*framebuffer_texture_2d)(GlEnum, GlEnum, GlEnum, GlUint, GlInt);
    void (*framebuffer_layer)(GlEnum, GlEnum, GlUint, GlInt, GlInt);
    void (*framebuffer_renderbuffer)(GlEnum, GlEnum, GlEnum, GlUint);
    void (*draw_buffers)(GlSize, const GlEnum*);
    void (*read_buffer)(GlEnum);
    void (*gen_renderbuffers)(GlSize, GlUint*);
    void (*delete_renderbuffers)(GlSize, const GlUint*);
    void (*bind_renderbuffer)(GlEnum, GlUint);
    void (*renderbuffer_storage_ms)(GlEnum, GlSize, GlEnum, GlSize, GlSize);
    void (*blit_framebuffer)(GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlBit, GlEnum);
    void (*viewport)(GlInt, GlInt, GlSize, GlSize);
    void (*scissor)(GlInt, GlInt, GlSize, GlSize);
    void (*enable)(GlEnum);
    void (*disable)(GlEnum);
    void (*clear_fv)(GlEnum, GlInt, const GlFloat*);
    void (*clear_iv)(GlEnum, GlInt, const GlInt*);
    void (*clear_uiv)(GlEnum, GlInt, const GlUint*);
    void (*color_mask)(GlBool, GlBool, GlBool, GlBool);
    void (*depth_mask)(GlBool);
    void (*stencil_mask)(GlUint);
    void (*stencil_mask_face)(GlEnum, GlUint);
    void (*stencil_func_face)(GlEnum, GlEnum, GlInt, GlUint);
    void (*stencil_op_face)(GlEnum, GlEnum, GlEnum, GlEnum);
    void (*polygon_offset)(GlFloat, GlFloat);
    void (*read_pixels)(GlInt, GlInt, GlSize, GlSize, GlEnum, GlEnum, void*);
    void (*pixel_store_i)(GlEnum, GlInt);
    void (*gen_buffers)(GlSize, GlUint*);
    void (*delete_buffers)(GlSize, const GlUint*);
    void (*bind_buffer)(GlEnum, GlUint);
    void (*bind_buffer_range)(GlEnum, GlUint, GlUint, GlSizePtr, GlSizePtr);
    void (*buffer_data)(GlEnum, GlSizePtr, const void*, GlEnum);
    void (*buffer_sub_data)(GlEnum, GlSizePtr, GlSizePtr, const void*);
    void (*copy_buffer)(GlEnum, GlEnum, GlSizePtr, GlSizePtr, GlSizePtr);
    void* (*map_buffer)(GlEnum, GlSizePtr, GlSizePtr, GlBit);
    GlBool (*unmap_buffer)(GlEnum);
    GlUint (*create_shader)(GlEnum);
    void (*shader_source)(GlUint, GlSize, const GlChar* const*, const GlInt*);
    void (*compile_shader)(GlUint);
    void (*get_shader_iv)(GlUint, GlEnum, GlInt*);
    void (*get_shader_log)(GlUint, GlSize, GlSize*, GlChar*);
    void (*delete_shader)(GlUint);
    GlUint (*create_program)(void);
    void (*attach_shader)(GlUint, GlUint);
    void (*bind_attrib)(GlUint, GlUint, const GlChar*);
    void (*feedback_varyings)(GlUint, GlSize, const GlChar* const*, GlEnum);
    void (*link_program)(GlUint);
    void (*get_program_iv)(GlUint, GlEnum, GlInt*);
    void (*get_program_log)(GlUint, GlSize, GlSize*, GlChar*);
    void (*use_program)(GlUint);
    void (*delete_program)(GlUint);
    GlUint (*block_index)(GlUint, const GlChar*);
    void (*block_binding)(GlUint, GlUint, GlUint);
    GlInt (*uniform_location)(GlUint, const GlChar*);
    void (*uniform_fv[4])(GlInt, GlSize, const GlFloat*);
    void (*uniform_iv[4])(GlInt, GlSize, const GlInt*);
    void (*uniform_uiv[4])(GlInt, GlSize, const GlUint*);
    void (*uniform_matrix[3][3])(GlInt, GlSize, GlBool, const GlFloat*);
    void (*enable_attrib)(GlUint);
    void (*disable_attrib)(GlUint);
    void (*attrib_pointer)(GlUint, GlInt, GlEnum, GlBool, GlSize, const void*);
    void (*attrib_ipointer)(GlUint, GlInt, GlEnum, GlSize, const void*);
    void (*attrib_divisor)(GlUint, GlUint);
    void (*attrib_4fv)(GlUint, const GlFloat*);
    void (*attrib_i4iv)(GlUint, const GlInt*);
    void (*attrib_i4uiv)(GlUint, const GlUint*);
    void (*draw_arrays)(GlEnum, GlInt, GlSize, GlSize);
    void (*draw_elements)(GlEnum, GlSize, GlEnum, const void*, GlSize);
    void (*begin_feedback)(GlEnum);
    void (*end_feedback)(void);
    void (*gen_queries)(GlSize, GlUint*);
    void (*delete_queries)(GlSize, const GlUint*);
    void (*begin_query)(GlEnum, GlUint);
    void (*end_query)(GlEnum);
    void (*query_uiv)(GlUint, GlEnum, GlUint*);
    void (*finish)(void);
    void (*flush)(void);
    void* (*fence_sync)(GlEnum, GlBit);
    GlEnum (*client_wait_sync)(void*, GlBit, u64);
    void (*delete_sync)(void*);
    void (*color_maski)(GlUint, GlBool, GlBool, GlBool, GlBool);
    void (*get_integer)(GlEnum, GlInt*);
    const u8* (*get_string)(GlEnum);
    GlEnum (*get_error)(void);
    void (*depth_func)(GlEnum);
    void (*cull_face)(GlEnum);
    void (*front_face)(GlEnum);
    void (*depth_range)(GlFloat, GlFloat);
    void (*blend_func_separate)(GlEnum, GlEnum, GlEnum, GlEnum);
    void (*blend_equation_separate)(GlEnum, GlEnum);
    void (*blend_color)(GlFloat, GlFloat, GlFloat, GlFloat);
    GlInt most_samples, most_draws;
} Gl;

extern Gl gl;

void gl_open_chip(const char* driver);
u32 gl_lacks(const char* extensions);
void chip_gl_wait(Chip* c);
#endif
