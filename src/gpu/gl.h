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
    EGL_NONE_           = 0x3038,
    EGL_RED_SIZE_       = 0x3024,
    EGL_GREEN_SIZE_     = 0x3023,
    EGL_BLUE_SIZE_      = 0x3022,
    EGL_ALPHA_SIZE_     = 0x3021,
    EGL_SURFACE_TYPE_   = 0x3033,
    EGL_PBUFFER_BIT_    = 0x0001,
    EGL_RENDERABLE_     = 0x3040,
    EGL_OPENGL_ES2_BIT_ = 0x0004,
    EGL_WIDTH_          = 0x3057,
    EGL_HEIGHT_         = 0x3056,
    EGL_CONTEXT_MAJOR_  = 0x3098,
    EGL_CONTEXT_MINOR_  = 0x30FB,
    EGL_OPENGL_ES_API_  = 0x30A0,
    EGL_PLATFORM_SURFACELESS_MESA_ = 0x31DD,
    GL_FALSE_           = 0,
    GL_TRUE_            = 1,
    GL_TRIANGLES_       = 4,
    GL_TRIANGLE_STRIP_  = 5,
    GL_TRIANGLE_FAN_    = 6,
    GL_POINTS_          = 0,
    GL_LINES_           = 1,
    GL_LINE_STRIP_      = 3,
    GL_TEXTURE_2D_      = 0x0DE1,
    GL_TEXTURE0_        = 0x84C0,
    GL_RGBA_            = 0x1908,
    GL_BGRA_            = 0x80E1,
    GL_UNSIGNED_BYTE_   = 0x1401,
    GL_FLOAT_           = 0x1406,
    GL_RGBA8_           = 0x8058,
    GL_FRAMEBUFFER_     = 0x8D40,
    GL_READ_FRAMEBUFFER_  = 0x8CA8,
    GL_DRAW_FRAMEBUFFER_  = 0x8CA9,
    GL_COLOR_ATTACHMENT0_ = 0x8CE0,
    GL_DEPTH_ATTACHMENT_  = 0x8D00,
    GL_STENCIL_ATTACHMENT_ = 0x8D20,
    GL_DEPTH_STENCIL_ATTACHMENT_ = 0x821A,
    GL_RENDERBUFFER_    = 0x8D41,
    GL_DEPTH24_STENCIL8_ = 0x88F0,
    GL_FRAMEBUFFER_COMPLETE_ = 0x8CD5,
    GL_COLOR_BUFFER_BIT_ = 0x4000,
    GL_DEPTH_BUFFER_BIT_ = 0x0100,
    GL_STENCIL_BUFFER_BIT_ = 0x0400,
    GL_ARRAY_BUFFER_    = 0x8892,
    GL_ELEMENT_ARRAY_BUFFER_ = 0x8893,
    GL_STATIC_DRAW_     = 0x88E4,
    GL_VERTEX_SHADER_   = 0x8B31,
    GL_FRAGMENT_SHADER_ = 0x8B30,
    GL_COMPILE_STATUS_  = 0x8B81,
    GL_LINK_STATUS_     = 0x8B82,
    GL_INFO_LOG_LENGTH_ = 0x8B84,
    GL_TEXTURE_MIN_FILTER_ = 0x2801,
    GL_TEXTURE_MAG_FILTER_ = 0x2800,
    GL_NEAREST_         = 0x2600,
    GL_LINEAR_          = 0x2601,
    GL_CLAMP_TO_EDGE_   = 0x812F,
    GL_UNPACK_ALIGNMENT_ = 0x0CF5,
    GL_PACK_ALIGNMENT_  = 0x0D05,
    GL_SCISSOR_TEST_    = 0x0C11,
    GL_BLEND_           = 0x0BE2,
    GL_DEPTH_TEST_      = 0x0B71,
    GL_STENCIL_TEST_    = 0x0B90,
    GL_CULL_FACE_       = 0x0B44,
    GL_FRONT_           = 0x0404,
    GL_BACK_            = 0x0405,
    GL_CW_              = 0x0900,
    GL_CCW_             = 0x0901,
    GL_BYTE_            = 0x1400,
    GL_SHORT_           = 0x1402,
    GL_UNSIGNED_SHORT_  = 0x1403,
    GL_INT_             = 0x1404,
    GL_UNSIGNED_INT_    = 0x1405,
    GL_HALF_FLOAT_      = 0x140B,
    GL_ACTIVE_UNIFORMS_ = 0x8B86,
    GL_MAX_SAMPLES_     = 0x8D57,
    GL_VERSION_         = 0x1F02
};

enum { FORMAT_RGBA8 = 70, FORMAT_BGRA8 = 80, FORMAT_BOTH = 260, FORMAT_DEPTH_FIRST = 250 };

typedef enum ThingKind { THING_NONE, THING_BUFFER, THING_TEXTURE, THING_PROGRAM } ThingKind;

typedef struct Uniform {
    i32 at[2];
    u8 base, rows, cols;
    i32 size;
    GlInt loc[2];
    char* name;
} Uniform;

typedef struct Thing {
    ThingKind kind;
    GlUint name;
    GlUint extra;
    u64 size;
    GpuTexture t;
    Uniform* uniforms;
    u32 nuniform;
    bool failed;
    bool cube;
} Thing;

typedef struct Chip {
    EglDisplay display;
    EglSurface surface;
    EglContext context;
    IpcShm in, out;
    VEC(Thing) things;
    Buf say;
    bool lost, slow, gles3;
    f64 most_ms;
    IpcChannel* channel;
    f64 told;
    GpuTarget target;
    GpuRaster raster;
    GpuTextures textures;
    GpuArrays arrays;
    Buf uniforms[2];
    bool target_known;
    GlUint fbo, read_fbo, depth_rb;
    u64 most_draw, most_submit, spent;
} Chip;

#include "chip.h"
void chip_bind_target(Chip* c);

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
    void (*tex_image_2d)(GlEnum, GlInt, GlInt, GlSize, GlSize, GlInt, GlEnum, GlEnum, const void*);
    void (*tex_sub_image_2d)(GlEnum, GlInt, GlInt, GlInt, GlSize, GlSize, GlEnum, GlEnum,
                             const void*);
    void (*tex_parameter_i)(GlEnum, GlEnum, GlInt);
    void (*gen_framebuffers)(GlSize, GlUint*);
    void (*delete_framebuffers)(GlSize, const GlUint*);
    void (*bind_framebuffer)(GlEnum, GlUint);
    void (*framebuffer_texture_2d)(GlEnum, GlEnum, GlEnum, GlUint, GlInt);
    void (*gen_renderbuffers)(GlSize, GlUint*);
    void (*delete_renderbuffers)(GlSize, const GlUint*);
    void (*bind_renderbuffer)(GlEnum, GlUint);
    void (*renderbuffer_storage)(GlEnum, GlEnum, GlSize, GlSize);
    void (*renderbuffer_storage_ms)(GlEnum, GlSize, GlEnum, GlSize, GlSize);
    void (*framebuffer_renderbuffer)(GlEnum, GlEnum, GlEnum, GlUint);
    GlEnum (*check_framebuffer)(GlEnum);
    void (*viewport)(GlInt, GlInt, GlSize, GlSize);
    void (*scissor)(GlInt, GlInt, GlSize, GlSize);
    void (*enable)(GlEnum);
    void (*disable)(GlEnum);
    void (*clear_color)(GlFloat, GlFloat, GlFloat, GlFloat);
    void (*clear_depth)(GlFloat);
    void (*clear_stencil)(GlInt);
    void (*clear)(GlBit);
    void (*color_mask)(GlBool, GlBool, GlBool, GlBool);
    void (*depth_mask)(GlBool);
    void (*stencil_mask)(GlUint);
    void (*read_pixels)(GlInt, GlInt, GlSize, GlSize, GlEnum, GlEnum, void*);
    void (*pixel_store_i)(GlEnum, GlInt);
    void (*blit_framebuffer)(GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlBit, GlEnum);
    void (*gen_buffers)(GlSize, GlUint*);
    void (*delete_buffers)(GlSize, const GlUint*);
    void (*bind_buffer)(GlEnum, GlUint);
    void (*buffer_data)(GlEnum, GlSizePtr, const void*, GlEnum);
    void (*buffer_sub_data)(GlEnum, GlSizePtr, GlSizePtr, const void*);
    GlUint (*create_shader)(GlEnum);
    void (*shader_source)(GlUint, GlSize, const GlChar* const*, const GlInt*);
    void (*compile_shader)(GlUint);
    void (*get_shader_iv)(GlUint, GlEnum, GlInt*);
    void (*get_shader_log)(GlUint, GlSize, GlSize*, GlChar*);
    void (*delete_shader)(GlUint);
    GlUint (*create_program)(void);
    void (*attach_shader)(GlUint, GlUint);
    void (*bind_attrib)(GlUint, GlUint, const GlChar*);
    void (*link_program)(GlUint);
    void (*get_program_iv)(GlUint, GlEnum, GlInt*);
    void (*get_program_log)(GlUint, GlSize, GlSize*, GlChar*);
    void (*use_program)(GlUint);
    void (*delete_program)(GlUint);
    GlInt (*uniform_location)(GlUint, const GlChar*);
    void (*uniform_1i)(GlInt, GlInt);
    void (*uniform_1fv)(GlInt, GlSize, const GlFloat*);
    void (*uniform_2fv)(GlInt, GlSize, const GlFloat*);
    void (*uniform_3fv)(GlInt, GlSize, const GlFloat*);
    void (*uniform_4fv)(GlInt, GlSize, const GlFloat*);
    void (*uniform_1iv)(GlInt, GlSize, const GlInt*);
    void (*uniform_2iv)(GlInt, GlSize, const GlInt*);
    void (*uniform_3iv)(GlInt, GlSize, const GlInt*);
    void (*uniform_4iv)(GlInt, GlSize, const GlInt*);
    void (*uniform_matrix_2fv)(GlInt, GlSize, GlBool, const GlFloat*);
    void (*uniform_matrix_3fv)(GlInt, GlSize, GlBool, const GlFloat*);
    void (*uniform_matrix_4fv)(GlInt, GlSize, GlBool, const GlFloat*);
    void (*enable_attrib)(GlUint);
    void (*disable_attrib)(GlUint);
    void (*attrib_pointer)(GlUint, GlInt, GlEnum, GlBool, GlSize, const void*);
    void (*attrib_divisor)(GlUint, GlUint);
    void (*attrib_4fv)(GlUint, const GlFloat*);
    void (*draw_arrays)(GlEnum, GlInt, GlSize);
    void (*draw_elements)(GlEnum, GlSize, GlEnum, const void*);
    void (*draw_arrays_inst)(GlEnum, GlInt, GlSize, GlSize);
    void (*draw_elements_inst)(GlEnum, GlSize, GlEnum, const void*, GlSize);
    void (*finish)(void);
    void (*depth_func)(GlEnum);
    void (*cull_face)(GlEnum);
    void (*front_face)(GlEnum);
    void (*depth_range)(GlFloat, GlFloat);
    void (*blend_func_separate)(GlEnum, GlEnum, GlEnum, GlEnum);
    void (*blend_equation_separate)(GlEnum, GlEnum);
    void (*blend_color)(GlFloat, GlFloat, GlFloat, GlFloat);
    const GlChar* (*get_string)(GlEnum);
} Gl;

extern Gl gl;
#endif
