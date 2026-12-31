#include "webgl.h"

static const GLFormat sized[] = {
    {GL_R8,
     GL_RED,
     GL_UNSIGNED_BYTE,
     {0, 0},
     10,
     GL_BASE_FLOAT,
     1,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {8, 0, 0, 0, 0, 0}},
    {GL_R8_SNORM,
     GL_RED,
     GL_BYTE,
     {0, 0},
     12,
     GL_BASE_FLOAT,
     1,
     GLF_FILTER,
     GLL_RGBA,
     {8, 0, 0, 0, 0, 0}},
    {GL_R16F,
     GL_RED,
     GL_HALF_FLOAT,
     {GL_FLOAT, 0},
     25,
     GL_BASE_FLOAT,
     2,
     GLF_RENDER | GLF_FILTER | GLF_FLOAT,
     GLL_RGBA,
     {16, 0, 0, 0, 0, 0}},
    {GL_R32F,
     GL_RED,
     GL_FLOAT,
     {0, 0},
     55,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FLOAT,
     GLL_RGBA,
     {32, 0, 0, 0, 0, 0}},
    {GL_R8UI,
     GL_RED_INTEGER,
     GL_UNSIGNED_BYTE,
     {0, 0},
     13,
     GL_BASE_UINT,
     1,
     GLF_RENDER,
     GLL_RGBA,
     {8, 0, 0, 0, 0, 0}},
    {GL_R8I,
     GL_RED_INTEGER,
     GL_BYTE,
     {0, 0},
     14,
     GL_BASE_INT,
     1,
     GLF_RENDER,
     GLL_RGBA,
     {8, 0, 0, 0, 0, 0}},
    {GL_R16UI,
     GL_RED_INTEGER,
     GL_UNSIGNED_SHORT,
     {0, 0},
     23,
     GL_BASE_UINT,
     2,
     GLF_RENDER,
     GLL_RGBA,
     {16, 0, 0, 0, 0, 0}},
    {GL_R16I,
     GL_RED_INTEGER,
     GL_SHORT,
     {0, 0},
     24,
     GL_BASE_INT,
     2,
     GLF_RENDER,
     GLL_RGBA,
     {16, 0, 0, 0, 0, 0}},
    {GL_R32UI,
     GL_RED_INTEGER,
     GL_UNSIGNED_INT,
     {0, 0},
     53,
     GL_BASE_UINT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {32, 0, 0, 0, 0, 0}},
    {GL_R32I,
     GL_RED_INTEGER,
     GL_INT,
     {0, 0},
     54,
     GL_BASE_INT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {32, 0, 0, 0, 0, 0}},
    {GL_RG8,
     GL_RG,
     GL_UNSIGNED_BYTE,
     {0, 0},
     30,
     GL_BASE_FLOAT,
     2,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {8, 8, 0, 0, 0, 0}},
    {GL_RG8_SNORM,
     GL_RG,
     GL_BYTE,
     {0, 0},
     32,
     GL_BASE_FLOAT,
     2,
     GLF_FILTER,
     GLL_RGBA,
     {8, 8, 0, 0, 0, 0}},
    {GL_RG16F,
     GL_RG,
     GL_HALF_FLOAT,
     {GL_FLOAT, 0},
     65,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER | GLF_FLOAT,
     GLL_RGBA,
     {16, 16, 0, 0, 0, 0}},
    {GL_RG32F,
     GL_RG,
     GL_FLOAT,
     {0, 0},
     105,
     GL_BASE_FLOAT,
     8,
     GLF_RENDER | GLF_FLOAT,
     GLL_RGBA,
     {32, 32, 0, 0, 0, 0}},
    {GL_RG8UI,
     GL_RG_INTEGER,
     GL_UNSIGNED_BYTE,
     {0, 0},
     33,
     GL_BASE_UINT,
     2,
     GLF_RENDER,
     GLL_RGBA,
     {8, 8, 0, 0, 0, 0}},
    {GL_RG8I,
     GL_RG_INTEGER,
     GL_BYTE,
     {0, 0},
     34,
     GL_BASE_INT,
     2,
     GLF_RENDER,
     GLL_RGBA,
     {8, 8, 0, 0, 0, 0}},
    {GL_RG16UI,
     GL_RG_INTEGER,
     GL_UNSIGNED_SHORT,
     {0, 0},
     63,
     GL_BASE_UINT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {16, 16, 0, 0, 0, 0}},
    {GL_RG16I,
     GL_RG_INTEGER,
     GL_SHORT,
     {0, 0},
     64,
     GL_BASE_INT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {16, 16, 0, 0, 0, 0}},
    {GL_RG32UI,
     GL_RG_INTEGER,
     GL_UNSIGNED_INT,
     {0, 0},
     103,
     GL_BASE_UINT,
     8,
     GLF_RENDER,
     GLL_RGBA,
     {32, 32, 0, 0, 0, 0}},
    {GL_RG32I,
     GL_RG_INTEGER,
     GL_INT,
     {0, 0},
     104,
     GL_BASE_INT,
     8,
     GLF_RENDER,
     GLL_RGBA,
     {32, 32, 0, 0, 0, 0}},
    {GL_RGB8,
     GL_RGB,
     GL_UNSIGNED_BYTE,
     {0, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGB,
     {8, 8, 8, 0, 0, 0}},
    {GL_SRGB8,
     GL_RGB,
     GL_UNSIGNED_BYTE,
     {0, 0},
     71,
     GL_BASE_FLOAT,
     4,
     GLF_FILTER | GLF_SRGB,
     GLL_RGB,
     {8, 8, 8, 0, 0, 0}},
    {GL_RGB565,
     GL_RGB,
     GL_UNSIGNED_BYTE,
     {GL_UNSIGNED_SHORT_5_6_5, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGB,
     {5, 6, 5, 0, 0, 0}},
    {GL_RGB8_SNORM,
     GL_RGB,
     GL_BYTE,
     {0, 0},
     72,
     GL_BASE_FLOAT,
     4,
     GLF_FILTER,
     GLL_RGB,
     {8, 8, 8, 0, 0, 0}},
    {GL_R11F_G11F_B10F,
     GL_RGB,
     GL_UNSIGNED_INT_10F_11F_11F_REV,
     {GL_HALF_FLOAT, GL_FLOAT},
     92,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER | GLF_FLOAT,
     GLL_RGBA,
     {11, 11, 10, 0, 0, 0}},
    {GL_RGB9_E5,
     GL_RGB,
     GL_UNSIGNED_INT_5_9_9_9_REV,
     {GL_HALF_FLOAT, GL_FLOAT},
     93,
     GL_BASE_FLOAT,
     4,
     GLF_FILTER,
     GLL_RGBA,
     {9, 9, 9, 0, 0, 0}},
    {GL_RGB16F,
     GL_RGB,
     GL_HALF_FLOAT,
     {GL_FLOAT, 0},
     115,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER,
     GLL_RGB,
     {16, 16, 16, 0, 0, 0}},
    {GL_RGB32F,
     GL_RGB,
     GL_FLOAT,
     {0, 0},
     125,
     GL_BASE_FLOAT,
     16,
     0,
     GLL_RGB,
     {32, 32, 32, 0, 0, 0}},
    {GL_RGB8UI,
     GL_RGB_INTEGER,
     GL_UNSIGNED_BYTE,
     {0, 0},
     73,
     GL_BASE_UINT,
     4,
     0,
     GLL_RGB,
     {8, 8, 8, 0, 0, 0}},
    {GL_RGB8I, GL_RGB_INTEGER, GL_BYTE, {0, 0}, 74, GL_BASE_INT, 4, 0, GLL_RGB, {8, 8, 8, 0, 0, 0}},
    {GL_RGB16UI,
     GL_RGB_INTEGER,
     GL_UNSIGNED_SHORT,
     {0, 0},
     113,
     GL_BASE_UINT,
     8,
     0,
     GLL_RGB,
     {16, 16, 16, 0, 0, 0}},
    {GL_RGB16I,
     GL_RGB_INTEGER,
     GL_SHORT,
     {0, 0},
     114,
     GL_BASE_INT,
     8,
     0,
     GLL_RGB,
     {16, 16, 16, 0, 0, 0}},
    {GL_RGB32UI,
     GL_RGB_INTEGER,
     GL_UNSIGNED_INT,
     {0, 0},
     123,
     GL_BASE_UINT,
     16,
     0,
     GLL_RGB,
     {32, 32, 32, 0, 0, 0}},
    {GL_RGB32I,
     GL_RGB_INTEGER,
     GL_INT,
     {0, 0},
     124,
     GL_BASE_INT,
     16,
     0,
     GLL_RGB,
     {32, 32, 32, 0, 0, 0}},
    {GL_RGBA8,
     GL_RGBA,
     GL_UNSIGNED_BYTE,
     {0, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {8, 8, 8, 8, 0, 0}},
    {GL_SRGB8_ALPHA8,
     GL_RGBA,
     GL_UNSIGNED_BYTE,
     {0, 0},
     71,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER | GLF_SRGB,
     GLL_RGBA,
     {8, 8, 8, 8, 0, 0}},
    {GL_RGBA8_SNORM,
     GL_RGBA,
     GL_BYTE,
     {0, 0},
     72,
     GL_BASE_FLOAT,
     4,
     GLF_FILTER,
     GLL_RGBA,
     {8, 8, 8, 8, 0, 0}},
    {GL_RGB5_A1,
     GL_RGBA,
     GL_UNSIGNED_BYTE,
     {GL_UNSIGNED_SHORT_5_5_5_1, GL_UNSIGNED_INT_2_10_10_10_REV},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {5, 5, 5, 1, 0, 0}},
    {GL_RGBA4,
     GL_RGBA,
     GL_UNSIGNED_BYTE,
     {GL_UNSIGNED_SHORT_4_4_4_4, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {4, 4, 4, 4, 0, 0}},
    {GL_RGB10_A2,
     GL_RGBA,
     GL_UNSIGNED_INT_2_10_10_10_REV,
     {0, 0},
     90,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {10, 10, 10, 2, 0, 0}},
    {GL_RGBA16F,
     GL_RGBA,
     GL_HALF_FLOAT,
     {GL_FLOAT, 0},
     115,
     GL_BASE_FLOAT,
     8,
     GLF_RENDER | GLF_FILTER | GLF_FLOAT,
     GLL_RGBA,
     {16, 16, 16, 16, 0, 0}},
    {GL_RGBA32F,
     GL_RGBA,
     GL_FLOAT,
     {0, 0},
     125,
     GL_BASE_FLOAT,
     16,
     GLF_RENDER | GLF_FLOAT,
     GLL_RGBA,
     {32, 32, 32, 32, 0, 0}},
    {GL_RGBA8UI,
     GL_RGBA_INTEGER,
     GL_UNSIGNED_BYTE,
     {0, 0},
     73,
     GL_BASE_UINT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {8, 8, 8, 8, 0, 0}},
    {GL_RGBA8I,
     GL_RGBA_INTEGER,
     GL_BYTE,
     {0, 0},
     74,
     GL_BASE_INT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {8, 8, 8, 8, 0, 0}},
    {GL_RGB10_A2UI,
     GL_RGBA_INTEGER,
     GL_UNSIGNED_INT_2_10_10_10_REV,
     {0, 0},
     91,
     GL_BASE_UINT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {10, 10, 10, 2, 0, 0}},
    {GL_RGBA16UI,
     GL_RGBA_INTEGER,
     GL_UNSIGNED_SHORT,
     {0, 0},
     113,
     GL_BASE_UINT,
     8,
     GLF_RENDER,
     GLL_RGBA,
     {16, 16, 16, 16, 0, 0}},
    {GL_RGBA16I,
     GL_RGBA_INTEGER,
     GL_SHORT,
     {0, 0},
     114,
     GL_BASE_INT,
     8,
     GLF_RENDER,
     GLL_RGBA,
     {16, 16, 16, 16, 0, 0}},
    {GL_RGBA32UI,
     GL_RGBA_INTEGER,
     GL_UNSIGNED_INT,
     {0, 0},
     123,
     GL_BASE_UINT,
     16,
     GLF_RENDER,
     GLL_RGBA,
     {32, 32, 32, 32, 0, 0}},
    {GL_RGBA32I,
     GL_RGBA_INTEGER,
     GL_INT,
     {0, 0},
     124,
     GL_BASE_INT,
     16,
     GLF_RENDER,
     GLL_RGBA,
     {32, 32, 32, 32, 0, 0}},
    {GL_DEPTH_COMPONENT16,
     GL_DEPTH_COMPONENT,
     GL_UNSIGNED_SHORT,
     {GL_UNSIGNED_INT, 0},
     250,
     GL_BASE_FLOAT,
     2,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 16, 0}},
    {GL_DEPTH_COMPONENT24,
     GL_DEPTH_COMPONENT,
     GL_UNSIGNED_INT,
     {0, 0},
     252,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 24, 0}},
    {GL_DEPTH_COMPONENT32F,
     GL_DEPTH_COMPONENT,
     GL_FLOAT,
     {0, 0},
     252,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 32, 0}},
    {GL_DEPTH24_STENCIL8,
     GL_DEPTH_STENCIL,
     GL_UNSIGNED_INT_24_8,
     {0, 0},
     260,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 24, 8}},
    {GL_DEPTH32F_STENCIL8,
     GL_DEPTH_STENCIL,
     GL_FLOAT_32_UNSIGNED_INT_24_8_REV,
     {0, 0},
     260,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 32, 8}},
};

static const GLFormat unsized[] = {
    {GL_RGBA,
     GL_RGBA,
     GL_UNSIGNED_BYTE,
     {0, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {8, 8, 8, 8, 0, 0}},
    {GL_RGBA,
     GL_RGBA,
     GL_UNSIGNED_SHORT_4_4_4_4,
     {0, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {4, 4, 4, 4, 0, 0}},
    {GL_RGBA,
     GL_RGBA,
     GL_UNSIGNED_SHORT_5_5_5_1,
     {0, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGBA,
     {5, 5, 5, 1, 0, 0}},
    {GL_RGB,
     GL_RGB,
     GL_UNSIGNED_BYTE,
     {0, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGB,
     {8, 8, 8, 0, 0, 0}},
    {GL_RGB,
     GL_RGB,
     GL_UNSIGNED_SHORT_5_6_5,
     {0, 0},
     70,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER,
     GLL_RGB,
     {5, 6, 5, 0, 0, 0}},
    {GL_LUMINANCE,
     GL_LUMINANCE,
     GL_UNSIGNED_BYTE,
     {0, 0},
     10,
     GL_BASE_FLOAT,
     1,
     GLF_FILTER,
     GLL_LUMINANCE,
     {0, 0, 0, 0, 0, 0}},
    {GL_LUMINANCE_ALPHA,
     GL_LUMINANCE_ALPHA,
     GL_UNSIGNED_BYTE,
     {0, 0},
     30,
     GL_BASE_FLOAT,
     2,
     GLF_FILTER,
     GLL_LUMINANCE_ALPHA,
     {0, 0, 0, 8, 0, 0}},
    {GL_ALPHA,
     GL_ALPHA,
     GL_UNSIGNED_BYTE,
     {0, 0},
     10,
     GL_BASE_FLOAT,
     1,
     GLF_FILTER,
     GLL_ALPHA,
     {0, 0, 0, 8, 0, 0}},
    {GL_RGBA,
     GL_RGBA,
     GL_FLOAT,
     {0, 0},
     125,
     GL_BASE_FLOAT,
     16,
     GLF_RENDER | GLF_FLOAT,
     GLL_RGBA,
     {32, 32, 32, 32, 0, 0}},
    {GL_RGB,
     GL_RGB,
     GL_FLOAT,
     {0, 0},
     125,
     GL_BASE_FLOAT,
     16,
     GLF_RENDER | GLF_FLOAT,
     GLL_RGB,
     {32, 32, 32, 0, 0, 0}},
    {GL_LUMINANCE,
     GL_LUMINANCE,
     GL_FLOAT,
     {0, 0},
     55,
     GL_BASE_FLOAT,
     4,
     0,
     GLL_LUMINANCE,
     {0, 0, 0, 0, 0, 0}},
    {GL_LUMINANCE_ALPHA,
     GL_LUMINANCE_ALPHA,
     GL_FLOAT,
     {0, 0},
     105,
     GL_BASE_FLOAT,
     8,
     0,
     GLL_LUMINANCE_ALPHA,
     {0, 0, 0, 32, 0, 0}},
    {GL_ALPHA, GL_ALPHA, GL_FLOAT, {0, 0}, 55, GL_BASE_FLOAT, 4, 0, GLL_ALPHA, {0, 0, 0, 32, 0, 0}},
    {GL_RGBA,
     GL_RGBA,
     GL_HALF_FLOAT_OES,
     {0, 0},
     115,
     GL_BASE_FLOAT,
     8,
     GLF_RENDER | GLF_FILTER | GLF_FLOAT,
     GLL_RGBA,
     {16, 16, 16, 16, 0, 0}},
    {GL_RGB,
     GL_RGB,
     GL_HALF_FLOAT_OES,
     {0, 0},
     115,
     GL_BASE_FLOAT,
     8,
     GLF_RENDER | GLF_FILTER | GLF_FLOAT,
     GLL_RGB,
     {16, 16, 16, 0, 0, 0}},
    {GL_LUMINANCE,
     GL_LUMINANCE,
     GL_HALF_FLOAT_OES,
     {0, 0},
     25,
     GL_BASE_FLOAT,
     2,
     GLF_FILTER,
     GLL_LUMINANCE,
     {0, 0, 0, 0, 0, 0}},
    {GL_LUMINANCE_ALPHA,
     GL_LUMINANCE_ALPHA,
     GL_HALF_FLOAT_OES,
     {0, 0},
     65,
     GL_BASE_FLOAT,
     4,
     GLF_FILTER,
     GLL_LUMINANCE_ALPHA,
     {0, 0, 0, 16, 0, 0}},
    {GL_ALPHA,
     GL_ALPHA,
     GL_HALF_FLOAT_OES,
     {0, 0},
     25,
     GL_BASE_FLOAT,
     2,
     GLF_FILTER,
     GLL_ALPHA,
     {0, 0, 0, 16, 0, 0}},
    {GL_SRGB_ALPHA_EXT,
     GL_SRGB_ALPHA_EXT,
     GL_UNSIGNED_BYTE,
     {0, 0},
     71,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER | GLF_FILTER | GLF_SRGB,
     GLL_RGBA,
     {8, 8, 8, 8, 0, 0}},
    {GL_SRGB_EXT,
     GL_SRGB_EXT,
     GL_UNSIGNED_BYTE,
     {0, 0},
     71,
     GL_BASE_FLOAT,
     4,
     GLF_FILTER | GLF_SRGB,
     GLL_RGB,
     {8, 8, 8, 0, 0, 0}},
    {GL_DEPTH_COMPONENT,
     GL_DEPTH_COMPONENT,
     GL_UNSIGNED_SHORT,
     {0, 0},
     250,
     GL_BASE_FLOAT,
     2,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 16, 0}},
    {GL_DEPTH_COMPONENT,
     GL_DEPTH_COMPONENT,
     GL_UNSIGNED_INT,
     {0, 0},
     252,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 24, 0}},
    {GL_DEPTH_STENCIL,
     GL_DEPTH_STENCIL,
     GL_UNSIGNED_INT_24_8,
     {0, 0},
     260,
     GL_BASE_FLOAT,
     4,
     GLF_RENDER,
     GLL_RGBA,
     {0, 0, 0, 0, 24, 8}},
};

static const GLFormat compressed[] = {
    {GL_COMPRESSED_RGB_S3TC_DXT1_EXT,
     0,
     0,
     {0, 0},
     130,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGB,
     {0}},
    {GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,
     0,
     0,
     {0, 0},
     130,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGBA_S3TC_DXT3_EXT,
     0,
     0,
     {0, 0},
     132,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGBA_S3TC_DXT5_EXT,
     0,
     0,
     {0, 0},
     134,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SRGB_S3TC_DXT1_EXT,
     0,
     0,
     {0, 0},
     131,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGB,
     {0}},
    {GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT,
     0,
     0,
     {0, 0},
     131,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT,
     0,
     0,
     {0, 0},
     133,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT,
     0,
     0,
     {0, 0},
     135,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RED_RGTC1_EXT,
     0,
     0,
     {0, 0},
     140,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SIGNED_RED_RGTC1_EXT,
     0,
     0,
     {0, 0},
     141,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RED_GREEN_RGTC2_EXT,
     0,
     0,
     {0, 0},
     142,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SIGNED_RED_GREEN_RGTC2_EXT,
     0,
     0,
     {0, 0},
     143,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGB_BPTC_SIGNED_FLOAT_EXT,
     0,
     0,
     {0, 0},
     150,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT_EXT,
     0,
     0,
     {0, 0},
     151,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGBA_BPTC_UNORM_EXT,
     0,
     0,
     {0, 0},
     152,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SRGB_ALPHA_BPTC_UNORM_EXT,
     0,
     0,
     {0, 0},
     153,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_R11_EAC,
     0,
     0,
     {0, 0},
     170,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SIGNED_R11_EAC,
     0,
     0,
     {0, 0},
     172,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RG11_EAC,
     0,
     0,
     {0, 0},
     174,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SIGNED_RG11_EAC,
     0,
     0,
     {0, 0},
     176,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGB8_ETC2,
     0,
     0,
     {0, 0},
     180,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGB,
     {0}},
    {GL_COMPRESSED_SRGB8_ETC2,
     0,
     0,
     {0, 0},
     181,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGB,
     {0}},
    {GL_COMPRESSED_RGB8_PUNCHTHROUGH_ALPHA1_ETC2,
     0,
     0,
     {0, 0},
     182,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SRGB8_PUNCHTHROUGH_ALPHA1_ETC2,
     0,
     0,
     {0, 0},
     183,
     GL_BASE_FLOAT,
     8,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGBA8_ETC2_EAC,
     0,
     0,
     {0, 0},
     178,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC,
     0,
     0,
     {0, 0},
     179,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_RGBA_ASTC_4x4_KHR,
     0,
     0,
     {0, 0},
     204,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED,
     GLL_RGBA,
     {0}},
    {GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4_KHR,
     0,
     0,
     {0, 0},
     186,
     GL_BASE_FLOAT,
     16,
     GLF_FILTER | GLF_COMPRESSED | GLF_SRGB,
     GLL_RGBA,
     {0}},
};

const GLFormat gl_format_drawing       = {.internal = GL_RGBA8,
                                          .format   = GL_RGBA,
                                          .type     = GL_UNSIGNED_BYTE,
                                          .mtl      = 80,
                                          .base     = GL_BASE_FLOAT,
                                          .bytes    = 4,
                                          .flags    = GLF_RENDER | GLF_FILTER,
                                          .bits     = {8, 8, 8, 8}};
const GLFormat gl_format_drawing_rgb   = {.internal = GL_RGB8,
                                          .format   = GL_RGB,
                                          .type     = GL_UNSIGNED_BYTE,
                                          .mtl      = 80,
                                          .base     = GL_BASE_FLOAT,
                                          .bytes    = 4,
                                          .flags    = GLF_RENDER | GLF_FILTER,
                                          .look     = GLL_RGB,
                                          .bits     = {8, 8, 8, 0}};
const GLFormat gl_format_drawing_depth = {.internal = GL_DEPTH24_STENCIL8,
                                          .format   = GL_DEPTH_STENCIL,
                                          .type     = GL_UNSIGNED_INT_24_8,
                                          .mtl      = 260,
                                          .base     = GL_BASE_FLOAT,
                                          .bytes    = 8,
                                          .flags    = GLF_RENDER,
                                          .bits     = {0, 0, 0, 0, 24, 8}};

/**
 * Tell whether a type goes with a format.
 * @param f (const GLFormat*)
 * @param type (u32)
 * @return (bool)
 */
static bool takes(const GLFormat* f, u32 type) {
    return f->type == type || (type && (f->also[0] == type || f->also[1] == type));
}

/**
 * Tell whether the extensions that old names need are there.
 * @param gl (const GL*)
 * @param f (const GLFormat*)
 * @return (bool)
 */
static bool allowed(const GL* gl, const GLFormat* f) {
    if (f->type == GL_FLOAT && f->base == GL_BASE_FLOAT)
        return gl_has(gl, GLX_TEXTURE_FLOAT);
    if (f->type == GL_HALF_FLOAT_OES)
        return gl_has(gl, GLX_TEXTURE_HALF);
    if (f->flags & GLF_SRGB)
        return gl_has(gl, GLX_SRGB);
    if (f->format == GL_DEPTH_COMPONENT || f->format == GL_DEPTH_STENCIL)
        return gl_has(gl, GLX_DEPTH_TEXTURE);
    return true;
}

/**
 * Find what a sized name stands for.
 * @param gl (const GL*)
 * @param internal (u32)
 * @return (const GLFormat*)
 */
const GLFormat* gl_format_sized(const GL* gl, u32 internal) {
    for (size_t i = 0; i < ARRAY_LEN(sized); i++)
        if (sized[i].internal == internal)
            return &sized[i];
    return NULL;
}

/**
 * Find a compressed format that is switched on.
 * @param gl (const GL*)
 * @param internal (u32)
 * @return (const GLFormat*)
 */
const GLFormat* gl_format_compressed(const GL* gl, u32 internal) {
    for (size_t i = 0; i < ARRAY_LEN(compressed); i++)
        if (compressed[i].internal == internal && gl_ext_format(gl, internal))
            return &compressed[i];
    return NULL;
}

/**
 * Tell whether a number is a name of a format or type that this context knows.
 * @param gl (const GL*)
 * @param format (u32)
 * @param type (u32)
 * @return (bool)
 */
static bool known(const GL* gl, u32 format, u32 type) {
    bool f = false, t = false;
    for (size_t i = 0; i < ARRAY_LEN(unsized); i++)
        if (allowed(gl, &unsized[i])) {
            f |= unsized[i].format == format;
            t |= unsized[i].type == type;
        }
    for (size_t i = 0; gl->webgl2 && i < ARRAY_LEN(sized); i++) {
        f |= sized[i].format == format;
        t |= takes(&sized[i], type);
    }
    return f && t;
}

/**
 * Find what the three numbers that script gives mean together; NULL, and which error it is.
 * @param gl (const GL*)
 * @param internal (u32)
 * @param format (u32)
 * @param type (u32)
 * @param error (u32*)
 * @return (const GLFormat*)
 */
const GLFormat* gl_format_of(const GL* gl, u32 internal, u32 format, u32 type, u32* error) {
    if (gl->webgl2) {
        const GLFormat* f = gl_format_sized(gl, internal);
        if (f && f->format == format && takes(f, type))
            return f;
        if (type == GL_HALF_FLOAT)
            type = GL_HALF_FLOAT_OES;
    }
    for (size_t i = 0; i < ARRAY_LEN(unsized); i++) {
        const GLFormat* f = &unsized[i];
        if (f->internal == internal && f->format == format && f->type == type && allowed(gl, f) &&
            !(gl->webgl2 && f->flags & GLF_SRGB))
            return f;
    }
    if (gl->webgl2 && type == GL_HALF_FLOAT_OES)
        type = GL_HALF_FLOAT;
    *error = known(gl, format, type) ? GL_INVALID_OPERATION : GL_INVALID_ENUM;
    return NULL;
}

/**
 * Return the channels of a format of script, 0 for a name that is none.
 * @param format (u32)
 * @return (int)
 */
static int channels(u32 format) {
    switch (format) {
    case GL_RED:
    case GL_RED_INTEGER:
    case GL_ALPHA:
    case GL_LUMINANCE:
    case GL_DEPTH_COMPONENT:
        return 1;
    case GL_RG:
    case GL_RG_INTEGER:
    case GL_LUMINANCE_ALPHA:
        return 2;
    case GL_RGB:
    case GL_RGB_INTEGER:
    case GL_SRGB_EXT:
        return 3;
    case GL_RGBA:
    case GL_RGBA_INTEGER:
    case GL_SRGB_ALPHA_EXT:
        return 4;
    default:
        return 0;
    }
}

/**
 * Return the bytes of one number of a type, or of all when they are packed.
 * @param type (u32)
 * @return (int)
 */
int gl_type_bytes(u32 type) {
    switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE:
        return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT:
    case GL_HALF_FLOAT:
    case GL_HALF_FLOAT_OES:
    case GL_UNSIGNED_SHORT_5_6_5:
    case GL_UNSIGNED_SHORT_4_4_4_4:
    case GL_UNSIGNED_SHORT_5_5_5_1:
        return 2;
    case GL_INT:
    case GL_UNSIGNED_INT:
    case GL_FLOAT:
    case GL_UNSIGNED_INT_24_8:
    case GL_UNSIGNED_INT_2_10_10_10_REV:
    case GL_INT_2_10_10_10_REV:
    case GL_UNSIGNED_INT_10F_11F_11F_REV:
    case GL_UNSIGNED_INT_5_9_9_9_REV:
        return 4;
    case GL_FLOAT_32_UNSIGNED_INT_24_8_REV:
        return 8;
    default:
        return 0;
    }
}

/**
 * Tell whether a type has all channels of a pixel in one number.
 * @param type (u32)
 * @return (bool)
 */
static bool packed(u32 type) {
    return type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 ||
           type == GL_UNSIGNED_SHORT_5_5_5_1 || type == GL_UNSIGNED_INT_24_8 ||
           type == GL_UNSIGNED_INT_2_10_10_10_REV || type == GL_UNSIGNED_INT_10F_11F_11F_REV ||
           type == GL_UNSIGNED_INT_5_9_9_9_REV || type == GL_FLOAT_32_UNSIGNED_INT_24_8_REV;
}

/**
 * Return the bytes of a pixel as script has it.
 * @param format (u32)
 * @param type (u32)
 * @return (int)
 */
int gl_pixel_bytes(u32 format, u32 type) {
    return gl_type_bytes(type) * (packed(type) ? 1 : channels(format));
}

typedef union Pixel {
    f32 f[4];
    u32 u[4];
    i32 i[4];
} Pixel;

/**
 * Read a float of 11 or 10 bits: five of them are the exponent.
 * @param v (u32)
 * @param mantissa (int)
 * @return (f32)
 */
static f32 small_float(u32 v, int mantissa) { return half_to((u16)(v << (10 - mantissa))); }

/**
 * Read a pixel whose channels are in one number.
 * @param type (u32)
 * @param p (const u8*)
 * @param o (Pixel*)
 * @return (void)
 */
static void read_packed(u32 type, const u8* p, Pixel* o) {
    u16 s;
    u32 v;
    memcpy(&s, p, 2);
    if (gl_type_bytes(type) > 2)
        memcpy(&v, p, 4);
    else
        v = s;
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5:
        *o = (Pixel){.f = {(f32)(v >> 11) / 31, (f32)(v >> 5 & 63) / 63, (f32)(v & 31) / 31, 1}};
        break;
    case GL_UNSIGNED_SHORT_4_4_4_4:
        *o = (Pixel){.f = {(f32)(v >> 12) / 15, (f32)(v >> 8 & 15) / 15, (f32)(v >> 4 & 15) / 15,
                           (f32)(v & 15) / 15}};
        break;
    case GL_UNSIGNED_SHORT_5_5_5_1:
        *o = (Pixel){.f = {(f32)(v >> 11) / 31, (f32)(v >> 6 & 31) / 31, (f32)(v >> 1 & 31) / 31,
                           (f32)(v & 1)}};
        break;
    case GL_UNSIGNED_INT_2_10_10_10_REV:
        *o = (Pixel){.f = {(f32)(v & 1023) / 1023, (f32)(v >> 10 & 1023) / 1023,
                           (f32)(v >> 20 & 1023) / 1023, (f32)(v >> 30) / 3}};
        break;
    case GL_UNSIGNED_INT_10F_11F_11F_REV:
        *o = (Pixel){.f = {small_float(v & 2047, 6), small_float(v >> 11 & 2047, 6),
                           small_float(v >> 22, 5), 1}};
        break;
    default: {
        const f32 k = ldexpf(1, (int)(v >> 27) - 24);
        for (int i = 0; i < 3; i++)
            o->f[i] = (f32)(v >> (9 * i) & 511) * k;
        o->f[3] = 1;
    }
    }
}

/**
 * Read one number as a float between 0 and 1, -1 and 1, or as it is.
 * @param type (u32)
 * @param p (const u8*)
 * @return (f32)
 */
static f32 read_float(u32 type, const u8* p) {
    u16 h;
    i16 s;
    u32 u;
    f32 f;
    switch (type) {
    case GL_UNSIGNED_BYTE:
        return (f32)*p / 255;
    case GL_BYTE:
        return MAX((f32) * (const i8*)p / 127, -1);
    case GL_UNSIGNED_SHORT:
        memcpy(&h, p, 2);
        return (f32)h / 65535;
    case GL_SHORT:
        memcpy(&s, p, 2);
        return MAX((f32)s / 32767, -1);
    case GL_HALF_FLOAT:
    case GL_HALF_FLOAT_OES:
        memcpy(&h, p, 2);
        return half_to(h);
    case GL_UNSIGNED_INT:
        memcpy(&u, p, 4);
        return (f32)((f64)u / 4294967295.0);
    default:
        memcpy(&f, p, 4);
        return f;
    }
}

/**
 * Read one number as an integer.
 * @param type (u32)
 * @param p (const u8*)
 * @return (u32)
 */
static u32 read_int(u32 type, const u8* p) {
    u16 h;
    i16 s;
    u32 u;
    switch (type) {
    case GL_UNSIGNED_BYTE:
        return *p;
    case GL_BYTE:
        return (u32)(i32) * (const i8*)p;
    case GL_UNSIGNED_SHORT:
        memcpy(&h, p, 2);
        return h;
    case GL_SHORT:
        memcpy(&s, p, 2);
        return (u32)(i32)s;
    default:
        memcpy(&u, p, 4);
        return u;
    }
}

/**
 * Read a pixel of script.
 * @param f (const GLFormat*)
 * @param format (u32)
 * @param type (u32)
 * @param p (const u8*)
 * @param o (Pixel*)
 * @return (void)
 */
static void read_pixel(const GLFormat* f, u32 format, u32 type, const u8* p, Pixel* o) {
    const int n = channels(format), each = gl_type_bytes(type);
    if (packed(type)) {
        read_packed(type, p, o);
        return;
    }
    if (f->base != GL_BASE_FLOAT) {
        *o = (Pixel){.u = {0, 0, 0, 1}};
        for (int i = 0; i < n; i++)
            o->u[i] = read_int(type, p + i * each);
        return;
    }
    *o = (Pixel){.f = {0, 0, 0, 1}};
    for (int i = 0; i < n; i++)
        o->f[i] = read_float(type, p + i * each);
}

/**
 * Return the channels that a format of the chip has.
 * @param mtl (u16)
 * @return (int)
 */
static int mtl_channels(u16 mtl) {
    return mtl < 30 || (mtl >= 53 && mtl <= 55) || mtl >= 250                    ? 1
           : (mtl < 40 || (mtl >= 60 && mtl < 70) || (mtl >= 103 && mtl <= 105)) ? 2
                                                                                 : 4;
}

/**
 * Return the type of the numbers in a format of the chip, as script would call it.
 * @param mtl (u16)
 * @return (u32)
 */
static u32 mtl_type(u16 mtl) {
    static const struct {
        u16 mtl[6];
        u32 type;
    } rows[] = {{{12, 32, 72, 14, 34, 74}, GL_BYTE},
                {{23, 63, 113, 250}, GL_UNSIGNED_SHORT},
                {{24, 64, 114}, GL_SHORT},
                {{25, 65, 115}, GL_HALF_FLOAT},
                {{53, 103, 123}, GL_UNSIGNED_INT},
                {{54, 104, 124}, GL_INT},
                {{55, 105, 125, 252}, GL_FLOAT},
                {{90, 91}, GL_UNSIGNED_INT_2_10_10_10_REV},
                {{92}, GL_UNSIGNED_INT_10F_11F_11F_REV},
                {{93}, GL_UNSIGNED_INT_5_9_9_9_REV}};

    for (size_t i = 0; i < ARRAY_LEN(rows); i++)
        for (size_t k = 0; k < ARRAY_LEN(rows[i].mtl); k++)
            if (rows[i].mtl[k] == mtl)
                return rows[i].type;
    return GL_UNSIGNED_BYTE;
}

/**
 * Write one float as a number of a type; what is outside of its range is clamped.
 * @param type (u32)
 * @param v (f32)
 * @param p (u8*)
 * @return (void)
 */
static void write_float(u32 type, f32 v, u8* p) {
    u16 h;
    if (type == GL_FLOAT) {
        memcpy(p, &v, 4);
        return;
    }
    if (type == GL_HALF_FLOAT || type == GL_HALF_FLOAT_OES) {
        h = half_of(v);
        memcpy(p, &h, 2);
        return;
    }
    v = isnan(v) ? 0 : v;
    if (type == GL_BYTE) {
        *(i8*)p = (i8)lrintf(CLAMP(v, -1, 1) * 127);
    } else if (type == GL_UNSIGNED_SHORT) {
        h = (u16)lrintf(CLAMP(v, 0, 1) * 65535);
        memcpy(p, &h, 2);
    } else {
        *p = (u8)lrintf(CLAMP(v, 0, 1) * 255);
    }
}

/**
 * Write one integer as a number of a type.
 * @param type (u32)
 * @param v (u32)
 * @param p (u8*)
 * @return (void)
 */
static void write_int(u32 type, u32 v, u8* p) { memcpy(p, &v, (size_t)gl_type_bytes(type)); }

/**
 * Return three floats with one exponent for all.
 * @param v (const f32*)
 * @return (u32)
 */
static u32 to_shared_exponent(const f32* v) {
    f32 c[3], most = 0;
    for (int i = 0; i < 3; i++) {
        c[i] = v[i] > 0 ? MIN(v[i], 65408) : 0;
        most = MAX(most, c[i]);
    }
    int e = most > 0 ? MAX(-16, (int)floorf(log2f(most))) + 16 : 0;
    f32 k = ldexpf(1, e - 24);
    if (floorf(most / k + 0.5f) >= 512) {
        e++;
        k *= 2;
    }
    return (u32)floorf(c[0] / k + 0.5f) | (u32)floorf(c[1] / k + 0.5f) << 9 |
           (u32)floorf(c[2] / k + 0.5f) << 18 | (u32)e << 27;
}

/**
 * Write a pixel as the chip has it.
 * @param f (const GLFormat*)
 * @param v (const Pixel*)
 * @param p (u8*)
 * @return (void)
 */
static void write_pixel(const GLFormat* f, const Pixel* v, u8* p) {
    const u32 type = mtl_type(f->mtl);
    const int n    = mtl_channels(f->mtl);
    u32 u;
    if (f->mtl == 90 || f->mtl == 91) {
        u = f->mtl == 91
                ? (v->u[0] & 1023) | (v->u[1] & 1023) << 10 | (v->u[2] & 1023) << 20 | v->u[3] << 30
                : (u32)lrintf(CLAMP(v->f[0], 0, 1) * 1023) |
                      (u32)lrintf(CLAMP(v->f[1], 0, 1) * 1023) << 10 |
                      (u32)lrintf(CLAMP(v->f[2], 0, 1) * 1023) << 20 |
                      (u32)lrintf(CLAMP(v->f[3], 0, 1) * 3) << 30;
        memcpy(p, &u, 4);
    } else if (f->mtl == 92) {
        u = small_float_of(v->f[0], 6) | small_float_of(v->f[1], 6) << 11 |
            small_float_of(v->f[2], 5) << 22;
        memcpy(p, &u, 4);
    } else if (f->mtl == 93) {
        u = to_shared_exponent(v->f);
        memcpy(p, &u, 4);
    } else {
        for (int i = 0; i < n; i++, p += gl_type_bytes(type))
            if (f->base == GL_BASE_FLOAT)
                write_float(type, v->f[i], p);
            else
                write_int(type, v->u[i], p);
    }
}

/**
 * Turn a row of pixels of script into what the chip has.
 * @param f (const GLFormat*)
 * @param format (u32)
 * @param type (u32)
 * @param from (const u8*)
 * @param to (u8*)
 * @param n (i32)
 * @param premultiply (bool)
 * @return (void)
 */
void gl_unpack_row(const GLFormat* f, u32 format, u32 type, const u8* from, u8* to, i32 n,
                   bool premultiply) {
    const int step  = gl_pixel_bytes(format, type);
    const u32 kept  = mtl_type(f->mtl);
    const bool half = type == GL_HALF_FLOAT_OES && kept == GL_HALF_FLOAT;
    if (!premultiply && (kept == type || half) && step == f->bytes &&
        (packed(type) || channels(format) == mtl_channels(f->mtl))) {
        memcpy(to, from, (size_t)n * (size_t)step);
        return;
    }
    if (!premultiply && f->mtl == 70 && type == GL_UNSIGNED_BYTE && channels(format) == 3) {
        for (i32 i = 0; i < n; i++, from += 3, to += 4) {
            memcpy(to, from, 3);
            to[3] = 255;
        }
        return;
    }
    const int alpha = format == GL_RGBA || format == GL_SRGB_ALPHA_EXT ? 3
                      : format == GL_LUMINANCE_ALPHA                   ? 1
                                                                       : 0;
    for (i32 i = 0; i < n; i++, from += step, to += f->bytes) {
        Pixel v;
        read_pixel(f, format, type, from, &v);
        for (int k = 0; premultiply && f->base == GL_BASE_FLOAT && k < alpha; k++)
            v.f[k] *= v.f[alpha];
        if (f->look == GLL_RGB && f->base == GL_BASE_FLOAT)
            v.f[3] = 1;
        write_pixel(f, &v, to);
    }
}

/**
 * Read a pixel as the chip has it.
 * @param f (const GLFormat*)
 * @param p (const u8*)
 * @param o (Pixel*)
 * @return (void)
 */
static void read_chip_pixel(const GLFormat* f, const u8* p, Pixel* o) {
    const u32 type = mtl_type(f->mtl);
    const int n = mtl_channels(f->mtl), each = gl_type_bytes(type);
    if (f->mtl == 91) {
        const u32 v = read_int(GL_UNSIGNED_INT, p);
        *o          = (Pixel){.u = {v & 1023, v >> 10 & 1023, v >> 20 & 1023, v >> 30}};
        return;
    }
    if (packed(type)) {
        read_packed(type, p, o);
        return;
    }
    *o = f->base == GL_BASE_FLOAT ? (Pixel){.f = {0, 0, 0, 1}} : (Pixel){.u = {0, 0, 0, 1}};
    for (int i = 0; i < n; i++, p += each)
        if (f->base == GL_BASE_FLOAT)
            o->f[f->mtl == 80 && i < 3 ? 2 - i : i] = read_float(type, p);
        else
            o->u[i] = read_int(type, p);
}

/**
 * Turn a row of pixels of the chip into what readPixels() was asked for.
 * @param f (const GLFormat*)
 * @param format (u32)
 * @param type (u32)
 * @param from (const u8*)
 * @param to (u8*)
 * @param n (i32)
 * @return (bool)
 */
bool gl_pack_row(const GLFormat* f, u32 format, u32 type, const u8* from, u8* to, i32 n) {
    const int step = gl_pixel_bytes(format, type), each = gl_type_bytes(type);
    const int want  = channels(format);
    const bool ints = format == GL_RGBA_INTEGER || format == GL_RED_INTEGER ||
                      format == GL_RG_INTEGER || format == GL_RGB_INTEGER;
    if (!step || ints != (f->base != GL_BASE_FLOAT))
        return false;
    if ((f->mtl == 70 && f->look == GLL_RGBA && format == GL_RGBA && type == GL_UNSIGNED_BYTE) ||
        (packed(type) && type == mtl_type(f->mtl))) {
        memcpy(to, from, (size_t)n * (size_t)step);
        return true;
    }
    if (packed(type))
        return false;
    for (i32 i = 0; i < n; i++, from += f->bytes) {
        Pixel v;
        read_chip_pixel(f, from, &v);
        if (f->look == GLL_RGB && !ints)
            v.f[3] = 1;
        if (format == GL_ALPHA)
            v.f[0] = v.f[3];
        for (int k = 0; k < want; k++, to += each)
            if (ints)
                write_int(type, v.u[k], to);
            else
                write_float(type, v.f[k], to);
    }
    return true;
}

/**
 * Write a pixel of a picture whose channels go into one number.
 * @param type (u32)
 * @param v (const f32[4])
 * @param to (u8*)
 * @return (bool)
 */
static bool write_picture_packed(u32 type, const f32 v[4], u8* to) {
    const Pixel px = {.f = {v[0], v[1], v[2], v[3]}};
    u16 h;
    switch (type) {
    case GL_UNSIGNED_SHORT_5_6_5:
        h = (u16)(lrintf(v[0] * 31) << 11 | lrintf(v[1] * 63) << 5 | lrintf(v[2] * 31));
        break;
    case GL_UNSIGNED_SHORT_4_4_4_4:
        h = (u16)(lrintf(v[0] * 15) << 12 | lrintf(v[1] * 15) << 8 | lrintf(v[2] * 15) << 4 |
                  lrintf(v[3] * 15));
        break;
    case GL_UNSIGNED_SHORT_5_5_5_1:
        h = (u16)(lrintf(v[0] * 31) << 11 | lrintf(v[1] * 31) << 6 | lrintf(v[2] * 31) << 1 |
                  lrintf(v[3]));
        break;
    case GL_UNSIGNED_INT_2_10_10_10_REV:
        write_pixel(&(GLFormat){.mtl = 90, .base = GL_BASE_FLOAT}, &px, to);
        return true;
    case GL_UNSIGNED_INT_10F_11F_11F_REV:
        write_pixel(&(GLFormat){.mtl = 92, .base = GL_BASE_FLOAT}, &px, to);
        return true;
    case GL_UNSIGNED_INT_5_9_9_9_REV:
        write_pixel(&(GLFormat){.mtl = 93, .base = GL_BASE_FLOAT}, &px, to);
        return true;
    default:
        return false;
    }
    memcpy(to, &h, 2);
    return true;
}

/**
 * Turn a row of a picture, straight or premultiplied RGBA bytes, into another format and type.
 * @param format (u32)
 * @param type (u32)
 * @param from (const u8*)
 * @param to (u8*)
 * @param n (i32)
 * @return (bool)
 */
bool gl_pack_picture_row(u32 format, u32 type, const u8* from, u8* to, i32 n) {
    const int want = channels(format), step = gl_pixel_bytes(format, type);
    const int each = gl_type_bytes(type);
    for (i32 i = 0; i < n; i++, from += 4, to += step) {
        f32 v[4];
        for (int k = 0; k < 4; k++)
            v[k] = (f32)from[k] / 255;
        if (packed(type)) {
            if (!write_picture_packed(type, v, to))
                return false;
            continue;
        }
        if (format == GL_ALPHA)
            v[0] = v[3];
        if (format == GL_LUMINANCE_ALPHA)
            v[1] = v[3];
        for (int k = 0; k < want; k++)
            write_float(type, v[k], to + k * each);
    }
    return true;
}
