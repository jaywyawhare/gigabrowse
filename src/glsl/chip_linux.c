#include "glsl.h"

/**
 * Return the text the chip of this system compiles.
 * @param p (const GlslProgram*)
 * @return (const Buf*)
 */
const Buf* glsl_chip_text(const GlslProgram* p) { return &p->glsl; }
