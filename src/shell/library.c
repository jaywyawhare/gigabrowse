#include "pages_priv.h"
#include "window_priv.h"
#include "os.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

#define INK LD(0x1d1d1f, 0xf1f1f3)
#define PAPER LD(0xffffff, 0x1c1c1e)
#define EDGE PX(1), KW(solid), LD(0xe0e0e5, 0x3a3a3f)
#define TOP_H 126
#define QUIET_MS 12000

static const CRule style[] = {
    R(SEL(TAG(main), CLASS("lib")), D(max_width, PX(820)), D(padding, PX(0), PX(24), PX(96))),
    R(SEL(TAG(button)), D(font, KW(inherit)), D(color, KW(inherit)), D(background, KW(none)),
      D(border, NUM(0)), D(padding, NUM(0)), D(margin, NUM(0)), D(text_align, KW(start))),
    R(SEL(CLASS("top")), D(position, KW(sticky)), D(top, NUM(0)), D(z_index, NUM(2)),
      D(background_color, PAPER), D(margin, PX(0), PX(-10)), D(padding, PX(36), PX(10), PX(10))),
    R(SEL(CLASS("bar")), D(display, KW(flex)), D(align_items, KW(center)),
      D(justify_content, KW(space_between)), D(gap, PX(16))),
    R(SEL(CLASS("bar"), DESC, TAG(h1)), D(margin, NUM(0))),
    R(SEL(CLASS("top"), DESC, TAG(form)), D(margin, PX(14), PX(0), PX(0))),
    R(SEL(TAG(input), IS_(focus)), D(outline, PX(3), KW(solid), RGBA(10, 108, 255, .28)),
      D(outline_offset, PX(-1)), D(border_color, RGB(0x0a6cff))),
    R(SEL(CLASS("found")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(4), PX(12)),
      D(margin, PX(4), PX(0), PX(0)), D(color, GREY), D(font_size, PX(13))),
    R(SEL(CLASS("found"), IS_(empty)), D(display, KW(none))),
    R(SEL(CLASS("flat")), D(font_size, PX(13)), D(font_weight, NUM(500)), D(padding, PX(3), PX(10)),
      D(border_radius, PX(6)), D(color, GREY), D(white_space, KW(nowrap))),
    R(SEL(CLASS("found"), DESC, CLASS("flat")), D(margin, PX(-3), PX(0)), D(color, INK),
      D(background_color, LD(0xececf0, 0x323236))),
    R(SEL(CLASS("tools"), DESC, CLASS("flat")), D(color, INK),
      D(background_color, LD(0xececf0, 0x323236)), D(padding, PX(4), PX(12))),
    R(SEL(CLASS("flat"), IS_(hover)), D(background_color, LD(0xe3e3e8, 0x3c3c41)), D(color, INK)),
    R(SEL(CLASS("flat"), IS_(active)), D(background_color, LD(0xd5d5db, 0x4a4a50))),
    R(SEL(TAG(button), IS_(focus_visible), OR, TAG(a), IS_(focus_visible)),
      D(outline, PX(2), KW(solid), RGB(0x0a6cff)), D(outline_offset, PX(1)),
      D(border_radius, PX(5))),
    R(SEL(CLASS("day")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(8)),
      D(margin, PX(16), PX(0), PX(0)), D(padding, PX(4), PX(0)), D(min_height, PX(34)),
      D(font_size, PX(13)), D(color, GREY), D(position, KW(sticky)), D(top, PX(TOP_H)),
      D(z_index, NUM(1)), D(background_color, PAPER)),
    R(SEL(TAG(section)), D(margin, PX(0), PX(-10)), D(padding, PX(0), PX(10))),
    R(SEL(ID("list"), CHILD, CLASS("row"), IS_(first_child)), D(margin_top, PX(8))),
    R(SEL(CLASS("day"), CHILD, ANY), D(white_space, KW(nowrap))),
    R(SEL(CLASS("day"), DESC, TAG(span)), D(overflow, KW(hidden)), D(text_overflow, KW(ellipsis))),
    R(SEL(CLASS("day"), DESC, TAG(h2)), D(margin, NUM(0)), D(color, INK)),
    R(SEL(CLASS("day"), DESC, CLASS("flat")), D(margin, PX(0)), D(margin_inline_start, KW(auto)),
      D(margin_inline_end, PX(-8)), D(padding, PX(3), PX(8))),
    R(SEL(CLASS("row")), D(display, KW(flex)), D(align_items, KW(flex_start)), D(gap, PX(12)),
      D(margin, PX(0), PX(-10)), D(padding, PX(7), PX(10)), D(border_radius, PX(8))),
    R(SEL(CLASS("row"), IS_(hover), OR, CLASS("row"), IS_(focus_within)),
      D(background_color, LD(0xf4f4f6, 0x27272a))),
    R(SEL(CLASS("row"), DESC, TAG(time)), D(color, GREY), D(width, PX(38)), D(flex, KW(none)),
      D(padding_top, PX(1)), D(font_size, PX(13)), D(font_variant_numeric, KW(tabular_nums))),
    R(SEL(CLASS("ico")), D(width, PX(16)), D(height, PX(16)), D(flex, KW(none)),
      D(margin_top, PX(2)), D(border_radius, PX(3))),
    M(CM_LIGHT, SEL(CLASS("ico"), CLASS("pale")), D(background_color, RGB(0x3c3d42)),
      D(box_shadow, PX(0), PX(0), PX(0), PX(1.5), RGB(0x3c3d42))),
    M(CM_DARK, SEL(CLASS("ico"), CLASS("ink")), D(background_color, RGB(0xe4e4e7)),
      D(box_shadow, PX(0), PX(0), PX(0), PX(1.5), RGB(0xe4e4e7))),
    R(SEL(TAG(span), CLASS("ico")), D(background_color, LD(0xe4e4e9, 0x3a3a3f)),
      D(color, LD(0x5f5f65, 0xb0b0b6)), D(font_size, PX(10)), D(font_weight, NUM(650)),
      D(line_height, PX(16)), D(text_align, KW(center))),
    R(SEL(CLASS("t")), D(flex, NUM(1)), D(min_width, NUM(0)), D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("t"), DESC, TAG(a), IS_(hover), OR, CLASS("t"), DESC, TAG(button), IS_(hover)),
      D(text_decoration, KW(underline))),
    R(SEL(CLASS("t"), DESC, CLASS("name")), D(display, KW(inline)), D(font_size, KW(inherit)),
      D(white_space, KW(normal)), D(overflow, KW(visible)), D(margin_inline_end, PX(8))),
    R(SEL(CLASS("name"), OR, CLASS("u"), OR, TAG(bdi)), D(unicode_bidi, KW(plaintext))),
    R(SEL(CLASS("u")), D(color, GREY), D(font_size, PX(13)), D(display, KW(inline))),
    R(SEL(TAG(button), CLASS("u"), IS_(hover)), D(color, INK), D(text_decoration, KW(underline))),
    R(SEL(CLASS("where")), D(display, KW(block)), D(color, GREY), D(font_size, PX(12)),
      D(line_height, NUM(1.4))),
    R(SEL(TAG(mark)), D(background_color, LD(0xffe9a3, 0x6b5714)), D(color, KW(inherit)),
      D(border_radius, PX(2))),
    R(SEL(CLASS("does")), D(display, KW(flex)), D(flex, KW(none)), D(gap, PX(2)),
      D(margin, PX(-2), PX(0))),
    R(SEL(CLASS("quiet")), D(opacity, NUM(0))),
    R(SEL(CLASS("row"), IS_(hover), DESC, CLASS("quiet"), OR, CLASS("row"), IS_(focus_within), DESC,
          CLASS("quiet"), OR, CLASS("day"), IS_(hover), DESC, CLASS("quiet"), OR, CLASS("quiet"),
          IS_(focus_visible)),
      D(opacity, NUM(1))),
    R(SEL(CLASS("cross")), D(margin_inline_end, PX(-3)), D(width, PX(25)), D(height, PX(25)),
      D(border_radius, PX(6)), D(color, GREY), D(font_size, PX(17)), D(line_height, PX(24)),
      D(text_align, KW(center))),
    R(SEL(CLASS("cross"), IS_(hover)), D(background_color, LD(0xe3e3e8, 0x3c3c41)), D(color, INK)),
    M(CM_MAX_W(400), SEL(TAG(main), CLASS("lib")), D(padding, PX(0), PX(14), PX(96))),
    M(CM_MAX_W(400), SEL(CLASS("row")), D(gap, PX(8))),
    M(CM_MAX_W(560), SEL(CLASS("t"), DESC, CLASS("u"), OR, CLASS("t"), DESC, CLASS("bare")),
      D(display, KW(block)), D(max_width, PCT(100)), D(margin, PX(0)), ELLIPSIS),
    M(CM_MAX_W(560), SEL(CLASS("does")), D(position, KW(relative))),
    M(CM_MAX_W(560), SEL(CLASS("does"), DESC, CLASS("quiet"), CLASS("flat")),
      D(position, KW(absolute)), D(inset_inline_end, PCT(100)), D(top, PX(0)),
      D(background_color, LD(0xf4f4f6, 0x27272a))),
    R(SEL(CLASS("tools")), D(display, KW(flex)), D(gap, PX(8)), D(position, KW(relative))),
    M(CM_MAX_W(560), SEL(CLASS("tools")), D(gap, PX(5))),
    M(CM_MAX_W(560), SEL(CLASS("tools"), CHILD, CLASS("flat")), D(padding_inline_start, PX(8)),
      D(padding_inline_end, PX(8))),
    R(SEL(CLASS("idle")), D(visibility, KW(hidden))),
    R(SEL(CLASS("menu")), D(display, KW(none)), D(position, KW(absolute)), D(top, PX(34)),
      D(inset_inline_end, PX(0)), D(width, PX(190)), D(padding, PX(5)), D(border_radius, PX(10)),
      D(border, EDGE), D(background_color, LD(0xffffff, 0x2a2a2d)),
      D(box_shadow, PX(0), PX(8), PX(28), RGBA(0, 0, 0, .2))),
    R(SEL(CLASS("open"), DESC, CLASS("menu")), D(display, KW(block))),
    R(SEL(CLASS("menu"), DESC, TAG(button)), D(display, KW(block)), D(width, PCT(100)),
      D(padding, PX(5), PX(10)), D(border_radius, PX(6)), D(font_size, PX(13))),
    R(SEL(CLASS("menu"), DESC, TAG(button), IS_(hover), OR, CLASS("menu"), DESC, TAG(button),
          IS_(focus)),
      D(background_color, RGB(0x0a6cff)), D(color, RGB(0xffffff)), D(outline, KW(none))),
    R(SEL(ID("marks")), D(position, KW(relative)), D(max_width, PX(1010)),
      D(padding_inline_start, PX(214))),
    R(SEL(ID("aside")), D(position, KW(absolute)), D(inset_inline_start, PX(24)), D(top, PX(44)),
      D(width, PX(168)), D(font_size, PX(13))),
    R(SEL(ID("aside"), CHILD, TAG(h2)), D(margin, PX(18), PX(0), PX(4), PX(9)),
      D(font_size, PX(12))),
    R(SEL(CLASS("one"), OR, CLASS("current"), OR, CLASS("keepit")), D(display, KW(flex)),
      D(align_items, KW(center)), D(gap, PX(8)), D(width, PCT(100)), D(min_width, NUM(0)),
      D(padding, PX(4), PX(9)), D(border_radius, PX(6))),
    R(SEL(CLASS("one"), IS_(hover), OR, CLASS("keepit"), IS_(hover)),
      D(background_color, LD(0xf0f0f3, 0x2a2a2d))),
    R(SEL(CLASS("current")), D(background_color, LD(0xe4e4e9, 0x3a3a3f)), D(font_weight, NUM(600))),
    R(SEL(CLASS("label")), D(flex, NUM(1)), D(min_width, NUM(0)), ELLIPSIS),
    R(SEL(CLASS("count")), D(color, GREY), D(font_weight, NUM(400)),
      D(font_variant_numeric, KW(tabular_nums))),
    R(SEL(CLASS("current"), DESC, CLASS("count")), D(color, KW(inherit))),
    R(SEL(CLASS("keepit")), D(color, LD(0x0a5fe0, 0x8ab8ff))),
    R(SEL(CLASS("pair")), D(display, KW(flex)), D(align_items, KW(center)), D(min_width, NUM(0))),
    R(SEL(CLASS("pair"), IS_(hover), DESC, CLASS("quiet"), OR, CLASS("pair"), IS_(focus_within),
          DESC, CLASS("quiet")),
      D(opacity, NUM(1))),
    M(CM_MAX_W(820), SEL(ID("marks")), D(padding_inline_start, PX(24))),
    M(CM_MAX_W(820), SEL(ID("aside")), D(position, KW(static)), D(width, KW(auto)),
      D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(4)), D(margin, PX(2), PX(0), PX(10))),
    M(CM_MAX_W(560), SEL(ID("marks"), DESC, CLASS("bar"), OR, ID("marks"), DESC, CLASS("tools")),
      D(flex_wrap, KW(wrap)), D(row_gap, PX(6))),
    M(CM_MAX_W(200), SEL(ID("marks"), DESC, TAG(h1)), D(font_size, PX(15)), D(min_width, NUM(0)),
      D(overflow_wrap, KW(anywhere))),
    M(CM_MAX_W(200), SEL(ID("marks"), DESC, CLASS("tools"), CHILD, CLASS("flat")),
      D(max_width, PCT(100)), D(white_space, KW(normal)), D(overflow_wrap, KW(anywhere))),
    M(CM_MAX_W(820), SEL(ID("aside"), CHILD, TAG(h2)), D(display, KW(none))),
    M(CM_MAX_W(820), SEL(ID("aside"), DESC, TAG(button)), D(width, KW(auto)),
      D(max_width, PX(180))),
    R(SEL(CLASS("passage"), OR, CLASS("own"), OR, CLASS("extra")), D(font_size, PX(13)),
      D(line_height, NUM(1.45)), D(color, GREY), D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("passage")), D(color, LD(0x3f3f44, 0xc9c9ce)), D(margin_top, PX(2))),
    R(SEL(CLASS("own")), D(color, INK), D(margin, PX(3), PX(0)), D(padding, PX(0)),
      D(padding_inline_start, PX(9)), D(border, PX(0), KW(solid), LD(0xf0c94f, 0x8a7226)),
      D(border_inline_start_width, PX(3))),
    R(SEL(CLASS("extra")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(gap, PX(0), PX(12))),
    R(SEL(CLASS("shot")), D(order, NUM(2)), D(width, PX(76)), D(height, PX(48)), D(flex, KW(none)),
      D(object_fit, KW(cover)), D(object_position, KW(top)), D(border_radius, PX(5)),
      D(margin, PX(2), PX(0)), D(border, PX(1), KW(solid), LD(0xe0e0e5, 0x3d3d42))),
    R(SEL(CLASS("grip")), D(width, PX(16)), D(flex, KW(none)), D(color, GREY), D(cursor, KW(grab)),
      D(text_align, KW(center)), D(user_select, KW(none)), D(margin_inline_end, PX(-4)),
      D(opacity, NUM(.8))),
    R(SEL(CLASS("row"), IS_(hover), DESC, CLASS("grip"), OR, CLASS("held"), DESC, CLASS("grip")),
      D(opacity, NUM(1))),
    R(SEL(CLASS("held")), D(opacity, NUM(.45))),
    R(SEL(CLASS("row"), CLASS("before")), D(box_shadow, PX(0), PX(-2), PX(0), RGB(0x0a6cff))),
    R(SEL(CLASS("row"), CLASS("after")), D(box_shadow, PX(0), PX(2), PX(0), RGB(0x0a6cff))),
    R(SEL(CLASS("row"), CLASS("into")),
      D(box_shadow, KW(inset), PX(0), PX(0), PX(0), PX(2), RGB(0x0a6cff))),
    R(SEL(CLASS("dir")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(6)),
      D(flex, KW(none)), D(color, GREY), D(height, PX(20)), D(margin_inline_start, PX(-2))),
    R(SEL(CLASS("dir"), CHILD, IS_(first_child)), D(transform, FN(rotate, DIM(-90, deg))),
      D(transition, IDENT("transform"), DIM(.14, s))),
    R(SEL(CLASS("dir"), CLASS("on"), CHILD, IS_(first_child)), D(transform, KW(none))),
    R(SEL(CLASS("key")), D(flex, KW(none)), D(min_width, PX(44)), D(padding, PX(1), PX(7)),
      D(border_radius, PX(5)), D(background_color, LD(0xececf0, 0x323236)), D(font_size, PX(13)),
      D(font_weight, NUM(600)), D(text_align, KW(center))),
    R(SEL(CLASS("edit")), D(flex, NUM(1)), D(margin, PX(2), PX(0)), D(display, KW(grid)),
      D(gap, PX(8)), D(min_width, NUM(0))),
    R(SEL(CLASS("edit"), DESC, CLASS("bar")), D(justify_content, KW(flex_start)), D(gap, PX(8))),
    R(SEL(CLASS("edit"), DESC, TAG(button)), D(font_size, PX(13)), D(padding, PX(4), PX(14))),
    R(SEL(CLASS("bad")), D(color, LD(0xc4281c, 0xff8a80)), D(font_size, PX(13))),
    R(SEL(CLASS("fault")), D(color, LD(0x9a5b00, 0xf0b25c))),
    R(SEL(CLASS("found"), DESC, CLASS("chosen")), D(background_color, RGB(0x0a6cff)),
      D(color, RGB(0xffffff))),
    R(SEL(CLASS("line")), D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(10))),
    R(SEL(CLASS("line"), CHILD, CLASS("k")), D(width, PX(72)), D(flex, KW(none)),
      D(font_size, PX(13)), D(white_space, KW(normal))),
    R(SEL(CLASS("line"), CHILD, TAG(input)), D(flex, NUM(1)), D(min_width, NUM(0))),
    R(SEL(CLASS("beside")), D(display, KW(flex)), D(gap, PX(4))),
    R(SEL(TAG(textarea)), D(font, KW(inherit)), D(flex, NUM(1)), D(min_width, NUM(0)),
      D(padding, PX(6), PX(11)), D(border, PX(1), KW(solid), LD(0xcfcfd6, 0x4a4a50)),
      D(border_radius, PX(8)), D(background_color, LD(0xffffff, 0x252528)), D(color, KW(inherit)),
      D(resize, KW(vertical))),
    R(SEL(TAG(textarea), IS_(focus)), D(outline, PX(3), KW(solid), RGBA(10, 108, 255, .28)),
      D(outline_offset, PX(-1)), D(border_color, RGB(0x0a6cff))),
    R(SEL(CLASS("edit"), CHILD, CLASS("bar")), D(flex_wrap, KW(wrap))),
    R(SEL(CLASS("kind")), D(width, PX(36)), D(height, PX(36)), D(line_height, PX(36)),
      D(flex, KW(none)), D(border_radius, PX(8)), D(text_align, KW(center)), D(font_size, PX(10)),
      D(font_weight, NUM(650)), D(color, GREY), D(background_color, LD(0xececf0, 0x323236))),
    R(SEL(CLASS("track")), D(height, PX(4)), D(margin, PX(6), PX(0), PX(4)),
      D(position, KW(relative)), D(border_radius, PX(2)),
      D(background_color, LD(0xdcdce2, 0x46464c)), D(overflow, KW(hidden))),
    R(SEL(CLASS("track"), CHILD, ANY), D(position, KW(absolute)), D(height, PCT(100)),
      D(width, PCT(0)), D(border_radius, PX(2)), D(background_color, RGB(0x0a6cff))),
    R(SEL(CLASS("unknown")), D(display, KW(none))),
    R(SEL(CLASS("sub")), D(font_variant_numeric, KW(tabular_nums))),
    R(SEL(CLASS("gone"), DESC, CLASS("name")), D(text_decoration, KW(line_through)),
      D(color, GREY)),
    R(SEL(CLASS("keys")), D(min_width, PX(84)), D(height, PX(26)), D(padding, PX(0), PX(9)),
      D(border_radius, PX(6)), D(font_size, PX(13)), D(line_height, PX(24)),
      D(text_align, KW(center)), D(white_space, KW(nowrap)),
      D(border, PX(1), KW(solid), LD(0xd9d9df, 0x47474d)),
      D(background_color, LD(0xffffff, 0x2a2a2d))),
    R(SEL(CLASS("keys"), IS_(hover)), D(border_color, LD(0xa9a9b3, 0x74747c))),
    R(SEL(CLASS("keys"), DESC, TAG(kbd)), D(font, KW(inherit)), D(letter_spacing, PX(1))),
    R(SEL(CLASS("keys"), DESC, TAG(kbd), ADJ, TAG(kbd)), D(margin_inline_start, PX(10)),
      D(color, GREY)),
    R(SEL(CLASS("none")), D(color, GREY)),
    R(SEL(CLASS("keys"), CLASS("on")), D(color, LD(0x0a5fe0, 0x8ab8ff)),
      D(border_color, RGB(0x0a6cff)),
      D(box_shadow, PX(0), PX(0), PX(0), PX(3), RGBA(10, 108, 255, .28))),
    R(SEL(CLASS("row"), DESC, CLASS("does")), D(gap, PX(6)), D(align_items, KW(center))),
    R(SEL(CLASS("here")), D(background_color, LD(0xf4f4f6, 0x27272a))),
    R(SEL(CLASS("here"), DESC, CLASS("where")), D(font_size, PX(13)), D(margin_top, PX(2)),
      D(max_width, PX(400))),
    R(SEL(CLASS("strong")), D(color, RGB(0xffffff)), D(background_color, RGB(0x0a6cff))),
    R(SEL(CLASS("strong"), IS_(hover)), D(color, RGB(0xffffff)),
      D(background_color, RGB(0x005ee6))),
    R(SEL(CLASS("tools"), DESC, CLASS("seg"), DESC, TAG(button)), D(padding, PX(3), PX(12))),
    R(SEL(CLASS("tools"), DESC, CLASS("seg"), DESC, TAG(button), IS_(hover)),
      D(background_color, LD(0xdfdfe4, 0x36363a))),
    R(SEL(CLASS("pick")), D(position, KW(relative)), D(width, PX(16)), D(height, PX(16)),
      D(flex, KW(none)), D(margin_top, PX(2))),
    R(SEL(CLASS("pick"), DESC, CLASS("ico")), D(display, KW(block)), D(margin, NUM(0))),
    R(SEL(CLASS("sign")), D(display, KW(block)), D(color, GREY)),
    R(SEL(CLASS("pick"), DESC, TAG(input)), D(position, KW(absolute)), D(top, PX(1)),
      D(inset_inline_start, PX(1)), D(margin, NUM(0)), D(width, PX(14)), D(height, PX(14)),
      D(opacity, NUM(0))),
    R(SEL(CLASS("row"), IS_(hover), DESC, CLASS("pick"), DESC, TAG(input), OR, CLASS("choosing"),
          DESC, CLASS("pick"), DESC, TAG(input), OR, CLASS("pick"), DESC, TAG(input),
          IS_(focus_visible)),
      D(opacity, NUM(1))),
    R(SEL(CLASS("row"), IS_(hover), DESC, CLASS("pick"), CHILD, IS_(first_child), OR,
          CLASS("choosing"), DESC, CLASS("pick"), CHILD, IS_(first_child), OR, CLASS("pick"),
          IS_(focus_within), CHILD, IS_(first_child)),
      D(opacity, NUM(0))),
    R(SEL(CLASS("in")), D(color, GREY), D(font_size, PX(13)), D(margin_inline_start, PX(10))),
    R(SEL(CLASS("wide"), DESC, TAG(time)), D(width, PX(46)), D(white_space, KW(nowrap))),
    R(SEL(CLASS("wide"), DESC, CLASS("part")), D(padding_inline_start, PX(96))),
    R(SEL(CLASS("part")), D(padding_inline_start, PX(88))),
    R(SEL(CLASS("noon"), DESC, TAG(time)), D(width, PX(62)), D(white_space, KW(nowrap))),
    R(SEL(CLASS("noon"), DESC, CLASS("part")), D(padding_inline_start, PX(112))),
    R(SEL(CLASS("day"), DESC, CLASS("all")), D(margin, PX(0)), D(margin_inline_start, KW(auto)),
      D(margin_inline_end, PX(-4))),
    R(SEL(CLASS("day"), DESC, CLASS("all"), ADJ, CLASS("flat")), D(margin, PX(0)),
      D(margin_inline_end, PX(-8))),
    R(SEL(CLASS("toast")), D(position, KW(fixed)), D(bottom, PX(22)), D(left, PX(0)),
      D(right, PX(0)), D(margin, PX(0), KW(auto)), D(width, KW(fit_content)), D(max_width, PCT(90)),
      D(display, KW(flex)), D(align_items, KW(center)), D(gap, PX(14)),
      D(padding, PX(8), PX(10), PX(8), PX(16)), D(border_radius, PX(12)),
      D(background_color, LD(0x2b2b2f, 0x45454b)), D(color, RGB(0xffffff)), D(font_size, PX(13)),
      D(box_shadow, PX(0), PX(6), PX(24), RGBA(0, 0, 0, .28)), D(z_index, NUM(3)),
      D(opacity, NUM(0)), D(visibility, KW(hidden)), D(transition, KW(all), DIM(.16, s))),
    M(CM_REDUCED_MOTION, SEL(CLASS("toast")), D(transition, KW(none))),
    R(SEL(CLASS("toast"), CLASS("on")), D(opacity, NUM(1)), D(visibility, KW(visible))),
    R(SEL(CLASS("toast"), DESC, TAG(span)), D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("toast"), DESC, TAG(button)), D(flex, KW(none)), D(font_weight, NUM(600)),
      D(padding, PX(3), PX(10)), D(border_radius, PX(7)),
      D(background_color, RGBA(255, 255, 255, .16))),
    R(SEL(CLASS("toast"), DESC, TAG(button), IS_(hover)),
      D(background_color, RGBA(255, 255, 255, .28))),
};

/**
 * Set an attribute from a format.
 * @param e (Element*)
 * @param name (const char*)
 * @param fmt (const char*)
 * @return (void)
 */
void set_data(Element* e, const char* name, const char* fmt, ...) {
    char v[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v, sizeof v, fmt, ap);
    va_end(ap);
    el_set(e, atom(str_c(name)), str_c(v));
}

/**
 * Return an attribute; {NULL,0} when it is absent.
 * @param e (const Element*)
 * @param name (const char*)
 * @return (Str)
 */
Str get_data(const Element* e, const char* name) { return el_get(e, atom(str_c(name))); }

/**
 * Return an attribute as a number, 0 when it is absent.
 * @param e (const Element*)
 * @param name (const char*)
 * @return (f64)
 */
f64 num_data(const Element* e, const char* name) {
    Str v = get_data(e, name);
    return v.n ? strtod(v.p, NULL) : 0;
}

/**
 * Return the first element in e with a class, or NULL.
 * @param e (Element*)
 * @param cls (const char*)
 * @return (Element*)
 */
Element* part_of(Element* e, const char* cls) {
    Atom c = atom(str_c(cls));
    for (Node* n = &e->n; n; n = node_next(n, &e->n))
        if (is_el(n) && el_has_class((Element*)n, c))
            return (Element*)n;
    return NULL;
}

/**
 * Return the element with a class around e, or e itself, or NULL.
 * @param e (Element*)
 * @param cls (const char*)
 * @return (Element*)
 */
static Element* around(Element* e, const char* cls) {
    Atom c = atom(str_c(cls));
    for (Node* n = e ? &e->n : NULL; n; n = n->parent)
        if (is_el(n) && el_has_class((Element*)n, c))
            return (Element*)n;
    return NULL;
}

/**
 * Return the row around an element, or NULL.
 * @param e (Element*)
 * @return (Element*)
 */
Element* row_of(Element* e) { return around(e, "row"); }

/**
 * Return the row after or before a node of the list, or NULL.
 * @param list (Element*)
 * @param from (Node*)
 * @param forward (bool)
 * @return (Element*)
 */
static Element* next_row(Element* list, Node* from, bool forward) {
    static Atom row;
    if (!row)
        row = ATOM("row");
    for (Node* n = from; n;) {
        n = forward ? node_next(n, &list->n) : node_prev(n, &list->n);
        if (is_el(n) && el_has_class((Element*)n, row))
            return (Element*)n;
    }
    return NULL;
}

/**
 * Append a button that does act.
 * @param parent (Element*)
 * @param cls (const char*)
 * @param act (const char*)
 * @param label (const char*)
 * @return (Element*)
 */
Element* put_button(Element* parent, const char* cls, const char* act, const char* label) {
    Element* b = say(parent, T_button, cls, str_c(label));
    el_set(b, A_type, S("button"));
    el_set(b, ATOM("data-do"), str_c(act));
    return b;
}

/**
 * Append a button with a cross that shows while the pointer or the focus is in its row.
 * @param parent (Element*)
 * @param act (const char*)
 * @param label (const char*) what it does, for those who do not see it
 * @return (Element*)
 */
Element* put_cross(Element* parent, const char* act, const char* label) {
    Element* b = put_button(parent, "cross quiet", act, "\xC3\x97");
    el_set(b, ATOM("aria-label"), tr_text(str_c(label)));
    el_set(b, A_title, tr_text(str_c(label)));
    return b;
}

/**
 * Append a text with the words that were searched for set off.
 * @param parent (Element*)
 * @param w (const Words*)
 * @param s (Str)
 * @return (void)
 */
void say_marked(Element* parent, const Words* w, Str s) {
    size_t at = 0, a, b;
    while (words_next(w, s, at, &a, &b)) {
        text(parent, str_sub(s, at, a));
        say(parent, T_mark, NULL, str_sub(s, a, b));
        at = b;
    }
    text(parent, str_sub(s, at, s.n));
}

/**
 * Append an address without what goes without saying, cut only when it is very long.
 * @param parent (Element*)
 * @param w (const Words*)
 * @param url (Str)
 * @return (void)
 */
void put_address(Element* parent, const Words* w, Str url) {
    enum { LONGEST = 400 };

    UrlDisplay u = omni_display(url);
    Buf b        = {0};
    buf_puts(&b, u.pre);
    buf_puts(&b, u.host);
    buf_puts(&b, u.rest);
    Str s = buf_str(&b);
    if (s.n > LONGEST) {
        size_t n = LONGEST;
        while (n && ((u8)s.p[n] & 0xc0) == 0x80)
            n--;
        s = str_sub(s, 0, n);
    }
    Element* one = add(parent, T_bdi, NULL);
    say_marked(one, w, s);
    if (s.n < b.n)
        text(one, S("\xE2\x80\xA6"));
    buf_free(&b);
}

/**
 * Append the icon of a site to a row, or a tile with its letter.
 * @param p (Profile*)
 * @param row (Element*)
 * @param url (Str)
 * @param c (IconCache*)
 * @return (void)
 */
void put_icon(Profile* p, Element* row, Str url, IconCache* c) {
    Str host = short_host(url), site = url_site_of(url);
    Buf* b = map_get(&c->hosts, site);
    if (!b) {
        b = xcalloc(1, sizeof *b);
        icon_url(p, url, b);
        map_set(&c->hosts, site, b);
    }
    if (b->n) {
        int tone = ui_icon_tone(profile_icon(p, url));
        image(row, tone < 0 ? "ico ink" : tone ? "ico pale" : "ico", buf_str(b));
        return;
    }
    char letter[2] = {*(host.n ? host : url).p, 0};
    if (ch_alpha(*letter))
        *letter &= ~0x20;
    Element* i = say(row, T_span, "ico", str_c(letter));
    el_set(i, ATOM("aria-hidden"), S("true"));
}

/**
 * Free what put_icon has kept.
 * @param c (IconCache*)
 * @return (void)
 */
void icon_cache_free(IconCache* c) {
    for (size_t i = 0; i < c->hosts.cap; i++)
        if (c->hosts.ents[i].used) {
            buf_free(c->hosts.ents[i].val);
            free(c->hosts.ents[i].val);
        }
    map_free(&c->hosts);
}

/**
 * Compute the midnights before and after a moment, in local time.
 * @param when (f64) wall_ms
 * @param from (f64*)
 * @param to (f64*)
 * @return (void)
 */
void day_bounds(f64 when, f64* from, f64* to) {
    time_t t = (time_t)(when / 1000);
    struct tm tm;
    os_local_time(t, &tm);
    tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    tm.tm_isdst                        = -1;
    struct tm next                     = tm;
    next.tm_mday++;
    *from = (f64)mktime(&tm) * 1000;
    *to   = (f64)mktime(&next) * 1000;
}

/**
 * Tell whether the user's system counts the hours to 12, as asked once.
 * @return (bool)
 */
static bool half_days(void) {
    static int known;
    char tag[96];
    if (!known) {
        os_locale(tag, sizeof tag);
        known = str_find(str_c(tag), S("-hc-h1")) >= 0 ? 2 : 1;
    }
    return known == 2;
}

/**
 * Write the time of day as the user's settings do.
 * @param when (f64) wall_ms
 * @param out (char[16])
 * @return (void)
 */
void clock_text(f64 when, char out[16]) {
    time_t t = (time_t)(when / 1000);
    struct tm tm;
    os_local_time(t, &tm);
    if (half_days())
        snprintf(out, 16, tm.tm_hour < 12 ? tr("%d:%02d AM") : tr("%d:%02d PM"),
                 (tm.tm_hour + 11) % 12 + 1, tm.tm_min);
    else
        strftime(out, 16, "%H:%M", &tm);
}

/**
 * Append the heading of a day: Today, Yesterday or the weekday, and the date.
 * @param list (Element*)
 * @param from (f64) its midnight
 * @return (Element*)
 */
static Element* put_day(Element* list, f64 from) {
    f64 today, tomorrow, yesterday, unused;
    day_bounds(wall_ms(), &today, &tomorrow);
    day_bounds(today - 36e5, &yesterday, &unused);
    time_t t = (time_t)(from / 1000), now = (time_t)(today / 1000);
    struct tm tm, this;
    os_local_time(t, &tm);
    os_local_time(now, &this);
    char name[40], date[60];
    words_time(name, sizeof name, "%A", &tm);
    words_time(date, sizeof date, tm.tm_year == this.tm_year ? "%e %B" : "%e %B %Y", &tm);
    bool near  = from == today || from == yesterday;
    Element *h = add(list, T_div, "day"), *title = add(h, T_h2, NULL);
    text(title, from == today ? S("Today") : from == yesterday ? S("Yesterday") : str_c(name));
    char full[104];
    snprintf(full, sizeof full, near ? "%s, %s" : "%.0s%s", name, date + (*date == ' '));
    say(h, T_span, NULL, str_c(full));
    return h;
}

/**
 * Append a row to a list, of which VoiceOver then says how many it has.
 * @param list (Element*)
 * @param cls (const char*)
 * @return (Element*)
 */
Element* listed_row(Element* list, const char* cls) {
    Element* r = add(list, T_div, cls);
    el_set(list, A_role, S("list"));
    el_set(r, A_role, S("listitem"));
    return r;
}

/**
 * Return the block that rows of the day of a moment go to: the last one of the list, or a new one
 * under a heading.
 * @param list (Element*)
 * @param when (f64) wall_ms
 * @param remove (const char*) the button in the heading, or NULL
 * @return (Element*)
 */
Element* day_block(Element* list, f64 when, const char* remove) {
    f64 from, to;
    Element* last = list->n.last ? as_el(list->n.last) : NULL;
    day_bounds(when, &from, &to);
    if (last && num_data(last, "data-from") == from)
        return last;
    Element* block = add(list, T_section, NULL);
    set_data(block, "data-from", "%.0f", from);
    Element* h = put_day(block, from);
    if (remove)
        put_button(h, "flat quiet", "day", remove);
    return block;
}

/**
 * Append an element with an id and return it.
 * @param parent (Element*)
 * @param tag (Atom)
 * @param cls (const char*)
 * @return (Element*)
 */
static Element* named(Element* parent, Atom tag, const char* cls) {
    Element* e = add(parent, tag, cls);
    el_set(e, A_id, str_c(cls));
    return e;
}

/**
 * Begin a page with a title, a search field and an empty list.
 * @param o (Doc*)
 * @param title (Str)
 * @param hint (const char*) in the empty field
 * @param query (Str)
 * @param out (Library*) free it with library_free
 * @return (void)
 */
void library_build(Doc* o, Str title, const char* hint, Str query, Library* out) {
    o->more    = style;
    o->nmore   = ARRAY_LEN(style);
    Element* m = page_head(o, title);
    *out       = (Library){.page = o->page};
    Element *top, *bar, *form;
    el_set(m, A_class, S("lib"));
    top  = add(m, T_header, "top");
    bar  = add(top, T_div, "bar");
    form = add(top, T_form, NULL);
    say(bar, T_h1, NULL, title);
    out->tools  = named(bar, T_div, "tools");
    out->search = named(form, T_input, "search");
    el_set(out->search, A_type, S("search"));
    el_set(out->search, A_name, S("q"));
    el_set(out->search, A_placeholder, tr_text(str_c(hint)));
    el_set(out->search, ATOM("aria-label"), tr_text(str_c(hint)));
    el_set(out->search, A_autocomplete, S("off"));
    el_set(out->search, A_autofocus, S(""));
    el_set(out->search, A_value, query);
    out->found = named(m, T_div, "found");
    el_set(out->found, A_role, S("status"));
    out->list = named(m, T_div, "list");
    if (half_days())
        el_set(as_el(m->n.parent), A_class, S("noon"));
    out->toast = named(m, T_div, "toast");
    el_set(out->toast, A_role, S("status"));
    words_parse(&out->words, query);
}

/**
 * Free the words of a library; the page keeps its elements.
 * @param l (Library*)
 * @return (void)
 */
void library_free(Library* l) { words_free(&l->words); }

/**
 * Find the parts of the page that is shown.
 * @param p (Page*)
 * @param out (Library*) free it with library_free
 * @return (bool) false when it is another page
 */
bool library_of(Page* p, Library* out) {
    Document* d = page_document(p);
    *out        = (Library){.page = p};
    if (!d)
        return false;
    out->tools  = doc_by_id(d, ATOM("tools"));
    out->search = doc_by_id(d, ATOM("search"));
    out->found  = doc_by_id(d, ATOM("found"));
    out->list   = doc_by_id(d, ATOM("list"));
    out->toast  = doc_by_id(d, ATOM("toast"));
    if (!out->tools || !out->search || !out->found || !out->list || !out->toast)
        return false;
    words_parse(&out->words, control_value(out->search));
    return true;
}

/**
 * Tell whether only some of the rows are wanted.
 * @param l (const Library*)
 * @return (bool)
 */
bool library_searching(const Library* l) { return l->words.n || l->words.site.n; }

/**
 * Take all children away from an element.
 * @param e (Element*)
 * @return (void)
 */
static void clear(Element* e) {
    while (e->n.first)
        node_remove(e->n.first);
}

/**
 * Take all rows and the line above them away.
 * @param l (Library*)
 * @return (void)
 */
void library_empty(Library* l) {
    clear(l->list);
    clear(l->found);
}

/**
 * Count the rows that are there.
 * @param l (const Library*)
 * @return (int)
 */
int library_rows(const Library* l) {
    int n = 0;
    for (Element* r = next_row(l->list, &l->list->n, true); r; r = next_row(l->list, &r->n, true))
        n++;
    return n;
}

/**
 * Tell whether the list ends less than two screens below what is shown.
 * @param l (const Library*)
 * @return (bool)
 */
bool library_wants_rows(const Library* l) {
    Box* b = box_of(&l->list->n);
    f32 x, y, w, h, dpr;
    if (!b)
        return false;
    page_scroll_pos(l->page, &x, &y);
    page_viewport(l->page, &w, &h, &dpr);
    Rect r = box_page_rect(b, false);
    return r.y + r.h < y + 3 * h;
}

/**
 * Put a text into the search field.
 * @param l (Library*)
 * @param query (Str)
 * @return (void)
 */
void library_search(Library* l, Str query) {
    control_set_value(l->search, query);
    page_control_text_changed(l->page, l->search);
    words_free(&l->words);
    words_parse(&l->words, query);
}

/**
 * Return the place in the list of the row that has the focus, or -1.
 * @param l (Library*)
 * @return (int)
 */
int library_focused_row(Library* l) {
    Element *now = page_focused(l->page), *row = now ? row_of(now) : NULL;
    l->by_keys = now && (now->state & EL_FOCUS_VISIBLE);
    int n      = 0;
    for (Element* r = next_row(l->list, &l->list->n, true); r; r = next_row(l->list, &r->n, true)) {
        if (r == row)
            return n;
        n++;
    }
    return -1;
}

/**
 * Give the focus to a row by its place, or to the one before when the list is shorter now.
 * @param l (Library*)
 * @param n (int) -1: leave the focus
 * @return (void)
 */
void library_focus_row(Library* l, int n) {
    Element *row = next_row(l->list, &l->list->n, true), *next = row;
    if (n < 0)
        return;
    while (n-- > 0 && (next = next_row(l->list, &row->n, true)))
        row = next;
    page_set_focus(l->page, row ? part_of(row, "name") : l->search, row && l->by_keys);
}

/**
 * Return what a row stands for: the address its name leads to, or the path of a file.
 * @param row (Element*)
 * @return (Str)
 */
static Str row_key(Element* row) {
    Element* name = part_of(row, "name");
    Str url       = name ? el_get(name, A_href) : S("");
    return url.n ? url : get_data(row, "data-path");
}

/**
 * Have the rows made anew.
 * @param l (Library*)
 * @param fill (void (*)(Library*))
 * @return (void)
 */
void library_refill(Library* l, void (*fill)(Library*)) {
    int n = library_focused_row(l), at = 0;
    if (n < 0) {
        fill(l);
        return;
    }
    char* key = str_dupz(row_key(row_of(page_focused(l->page))));
    fill(l);
    for (Element* r = next_row(l->list, &l->list->n, true); r; r = next_row(l->list, &r->n, true)) {
        if (str_eq(row_key(r), str_c(key))) {
            n = at;
            break;
        }
        at++;
    }
    free(key);
    library_focus_row(l, n);
}

/**
 * Append a title in quotation marks, cut when it would fill the message.
 * @param e (Element*)
 * @param title (Str)
 * @return (void)
 */
static void put_quoted(Element* e, Str title) {
    size_t n = MIN(title.n, (size_t)80);
    while (n < title.n && n && ((u8)title.p[n] & 0xc0) == 0x80)
        n--;
    text(e, S("\xE2\x80\x9C"));
    say(e, T_bdi, NULL, str_trim(str_sub(title, 0, n)));
    text(e, n < title.n ? S("\xE2\x80\xA6\xE2\x80\x9D") : S("\xE2\x80\x9D"));
}

static int messages;

/**
 * Take the message away.
 * @param l (Library*)
 * @return (void)
 */
void library_quiet(Library* l) { el_set(l->toast, A_class, S("toast")); }

/**
 * Return the button of the message while it offers to undo something, or NULL.
 * @param p (Page*) or NULL
 * @return (Element*)
 */
Element* library_undo(Page* p) {
    Document* d = p ? page_document(p) : NULL;
    Element* t  = d ? doc_by_id(d, ATOM("toast")) : NULL;
    return t && el_has_class(t, ATOM("on")) ? el_next_sibling(el_first_child(&t->n)) : NULL;
}

/**
 * Timer callback: end the message it was set for.
 * @param c (JSCall*) data: Page
 * @return (JSValue)
 */
static JSValue message_over(JSCall* c) {
    Library l;
    if (library_of(c->data, &l) && (int)num_data(l.toast, "data-n") == c->magic)
        library_quiet(&l);
    library_free(&l);
    return JS_UNDEFINED;
}

/**
 * Have the message end after a while (page_call callback).
 * @param p (Page*)
 * @param cx (JSContext*)
 * @param ud (void*)
 * @return (void)
 */
static void start_timer(Page* p, JSContext* cx, void* ud) {
    JSValue later = js_get(cx, js_global(cx), S("setTimeout"));
    JSValue av[]  = {js_function(cx, S("over"), message_over, 0, messages, p), js_int(QUIET_MS)};
    if (js_is_function(later))
        js_call(cx, later, js_global(cx), 2, av);
}

/**
 * Say what was done.
 * @param l (Library*)
 * @param undo (bool) with a button that undoes it
 * @param before (const char*)
 * @param title (Str) in quotation marks; empty for none
 * @param after (const char*)
 * @return (void)
 */
void library_say(Library* l, bool undo, const char* before, Str title, const char* after) {
    clear(l->toast);
    Element* words = say(l->toast, T_span, NULL, str_c(before));
    if (title.n)
        put_quoted(words, title);
    text(words, str_c(after));
    if (undo)
        put_button(l->toast, NULL, "undo", "Undo");
    messages = (messages + 1) & 0x7fff;
    set_data(l->toast, "data-n", "%d", messages);
    el_set(l->toast, A_class, S("toast on"));
    page_call(l->page, start_timer, NULL);
}

/**
 * Go up or down a row with the arrow keys; from the first one to the search field.
 * @param ev (const LiveEvent*)
 * @param l (Library*)
 * @param down (bool)
 * @return (bool)
 */
static bool step(const LiveEvent* ev, Library* l, bool down) {
    Element* row = row_of(ev->target);
    if (row && el_is(&ev->target->n, T_input))
        return false;
    if (!row && ev->target != l->search)
        return false;
    Element* to = row    ? next_row(l->list, &row->n, down)
                  : down ? next_row(l->list, &l->list->n, true)
                         : NULL;
    if (to) {
        page_set_focus(l->page, part_of(to, "name"), true);
        page_scroll_into_view(l->page, to, S("center"), S("nearest"), false);
    } else if (row && !down) {
        page_set_focus(l->page, l->search, false);
        page_scroll_to(l->page, 0, 0, false);
    }
    return row || down;
}

/**
 * Open or close the menu beside the title.
 * @param tools (Element*)
 * @param open (bool)
 * @return (void)
 */
static void set_menu(Element* tools, bool open) {
    el_set(tools, A_class, open ? S("tools open") : S("tools"));
    Element* b = part_of(tools, "opens");
    if (b)
        el_set(b, ATOM("aria-expanded"), open ? S("true") : S("false"));
}

/**
 * Do what keys and clicks mean in the menu beside the title.
 * @param ev (const LiveEvent*)
 * @param l (Library*)
 * @return (bool)
 */
static bool menu_event(const LiveEvent* ev, Library* l) {
    Element *tools = l->tools, *menu = part_of(tools, "menu");
    bool open = el_has_class(tools, ATOM("open"));
    if (!menu)
        return false;
    if (str_eq(ev->type, S("click"))) {
        bool toggle = str_eq(ev->act, S("menu"));
        if (toggle || open)
            set_menu(tools, toggle && !open);
        if (toggle && !open && str_eq(ev->key, S("key")))
            page_set_focus(ev->page, el_first_child(&menu->n), true);
        return toggle;
    }
    if (!open || !str_eq(ev->type, S("keydown")))
        return false;
    bool down = str_eq(ev->key, S("ArrowDown")), up = str_eq(ev->key, S("ArrowUp"));
    if (str_eq(ev->key, S("Escape"))) {
        set_menu(tools, false);
        page_set_focus(ev->page, part_of(tools, "opens"), true);
        return true;
    }
    if (!down && !up)
        return false;
    Element* to = !node_contains(&menu->n, &ev->target->n) ? el_first_child(&menu->n)
                  : down                                   ? el_next_sibling(ev->target)
                                                           : el_prev_sibling(ev->target);
    if (to)
        page_set_focus(ev->page, to, true);
    return true;
}

/**
 * Handle the keys and the menu that all three pages have.
 * @param ev (const LiveEvent*)
 * @return (bool) true: nobody else has to
 */
bool library_event(const LiveEvent* ev) {
    Library l;
    bool done = false;
    if (str_eq(ev->type, S("submit")))
        return true;
    if (!library_of(ev->page, &l) || !ev->target)
        done = false;
    else if (menu_event(ev, &l))
        done = true;
    else if (str_eq(ev->type, S("keydown")) && !ev->alt && !ev->meta && !ev->ctrl)
        done = (str_eq(ev->key, S("ArrowDown")) && step(ev, &l, true)) ||
               (str_eq(ev->key, S("ArrowUp")) && step(ev, &l, false));
    library_free(&l);
    return done;
}

/**
 * Read a property of an event as a truth value.
 * @param cx (JSContext*)
 * @param o (JSValue)
 * @param name (Str)
 * @return (bool)
 */
static bool flag(JSContext* cx, JSValue o, Str name) { return js_get(cx, o, name) == JS_TRUE; }

/**
 * Take Command-Z outside of the fields, which have their own, for a click on Undo while the message
 * offers it.
 * @param ev (LiveEvent*)
 * @return (void)
 */
static void take_undo(LiveEvent* ev) {
    if (!ev->meta || ev->alt || ev->ctrl || !str_eq(ev->key, S("z")) ||
        (ev->target && (el_is(&ev->target->n, T_input) || el_is(&ev->target->n, T_textarea))))
        return;
    Element* undo = library_undo(ev->page);
    if (!undo)
        return;
    ev->type   = S("click");
    ev->target = ev->button = undo;
    ev->act                 = get_data(undo, "data-do");
}

/**
 * Listener of a page: hand the event to its handler, and cancel it when that has dealt with it.
 * @param c (JSCall*) data: Page, magic: LibraryKind
 * @return (JSValue)
 */
static JSValue on_event(JSCall* c) {
    static bool (*const handlers[])(const LiveEvent*) = {
        history_event,   bookmarks_event, downloads_event, passwords_event,
        shortcuts_event, passkeys_event,  searches_event,  autofill_event,
        archive_event,   sync_event,      signins_event,   phone_event};
    JSContext* cx = c->cx;
    JSValue e     = js_argn(c, 0);
    Arena a       = {0};
    LiveEvent ev  = {.page = c->data, .key = S("")};
    Node* n       = web_unwrap_node(js_get(cx, e, S("target")));
    ev.target     = is_el(n) || !n ? as_el(n) : as_el(n->parent);
    ev.type       = js_to_str(cx, js_get(cx, e, S("type")), &a);
    for (Node* k = ev.target ? &ev.target->n : NULL; k && !ev.button; k = k->parent)
        if (is_el(k) && el_has((Element*)k, ATOM("data-do")))
            ev.button = (Element*)k;
    if (ev.button)
        ev.act = get_data(ev.button, "data-do");
    if (str_eq(ev.type, S("keydown")))
        ev.key = js_to_str(cx, js_get(cx, e, S("key")), &a);
    ev.alt  = flag(cx, e, S("altKey"));
    ev.meta = flag(cx, e, S("metaKey"));
    ev.ctrl = flag(cx, e, S("ctrlKey"));
    f64 v;
    if (js_to_number(cx, js_get(cx, e, S("detail")), &v) && v == 0 && str_eq(ev.type, S("click")))
        ev.key = S("key");
    if (js_to_number(cx, js_get(cx, e, S("pageY")), &v) && isfinite(v))
        ev.y = (f32)v;
    if (js_has_exception(cx))
        js_take_exception(cx);
    take_undo(&ev);
    if (handlers[c->magic](&ev))
        js_call(cx, js_get(cx, e, S("preventDefault")), e, 0, NULL);
    arena_free(&a);
    return JS_UNDEFINED;
}

/**
 * Add the listeners (page_call callback).
 * @param p (Page*)
 * @param cx (JSContext*)
 * @param ud (void*) LibraryKind*
 * @return (void)
 */
static void add_listeners(Page* p, JSContext* cx, void* ud) {
    static const char* const types[] = {"click",       "input",     "submit",        "keydown",
                                        "pointerdown", "pointerup", "pointercancel", "pointermove",
                                        "scroll",      "focus"};
    JSValue window = js_global(cx), on = js_get(cx, window, S("addEventListener"));
    JSValue fn = js_function(cx, S("on"), on_event, 1, *(LibraryKind*)ud, p);
    for (size_t i = 0; i < ARRAY_LEN(types); i++)
        js_call(cx, on, window, 2, (JSValue[]){js_string(cx, str_c(types[i])), fn});
}

/**
 * Hand the events of a page to the handler of its kind.
 * @param p (Page*) or NULL, when only the nodes are wanted
 * @param kind (LibraryKind)
 * @return (void)
 */
void library_listen(Page* p, LibraryKind kind) {
    if (p)
        page_call(p, add_listeners, &kind);
}

static const char* const urls[] = {"about:history",   "about:bookmarks", "about:downloads",
                                   "about:passwords", "about:shortcuts", "about:passkeys",
                                   "about:searches",  "about:autofill",  "about:archive",
                                   "about:sync",      "about:signins",   "about:phone"};
_Static_assert(ARRAY_LEN(urls) == LIB__N, "each LibraryKind has its page");

/**
 * Tell whether one of our pages follows every change by itself and need not be loaded again.
 * @param url (Str)
 * @return (bool)
 */
bool pages_live(Str url) {
    for (size_t i = 0; i < ARRAY_LEN(urls); i++)
        if (str_starts(url, str_c(urls[i])))
            return true;
    return false;
}

/**
 * Tell whether one of our pages is in front in a window.
 * @param k (LibraryKind)
 * @return (bool)
 */
bool pages_shown(LibraryKind k) {
    for (size_t i = 0; i < app.wins.n; i++) {
        const Tab* t   = win_tab(app.wins.p[i]);
        const Url* url = t && t->page ? page_url(t->page) : NULL;
        if (url && str_starts(url->href, str_c(urls[k])))
            return true;
    }
    return false;
}

/**
 * Note that what a page shows has changed; it is brought up to date soon.
 * @param k (LibraryKind)
 * @return (void)
 */
void pages_touch(LibraryKind k) {
    app.touched |= 1u << k;
    plat_wake();
}

/**
 * page_call callback: bring a page up to date.
 * @param p (Page*)
 * @param cx (JSContext*)
 * @param ud (void*) LibraryKind*
 * @return (void)
 */
static void refresh(Page* p, JSContext* cx, void* ud) {
    static void (*const with[])(Page*) = {history_refresh,   bookmarks_refresh, downloads_refresh,
                                          passwords_refresh, shortcuts_refresh, passkeys_refresh,
                                          searches_refresh,  autofill_refresh,  archive_refresh,
                                          sync_refresh,      signins_refresh,   phone_refresh};
    with[*(LibraryKind*)ud](p);
    page_mark_dirty(p);
}

/**
 * Bring the open pages up to date with what was touched.
 * @return (void)
 */
void pages_refresh(void) {
    u32 due = app.touched;
    if (!due || app.in_page)
        return;
    app.touched = 0;
    if (due & (1u << LIB_HISTORY | 1u << LIB_BOOKMARKS | 1u << LIB_KEYS))
        start_changed(NULL);
    for (size_t i = 0; i < app.wins.n; i++)
        for (size_t k = 0; k < app.wins.p[i]->tabs.n; k++)
            for (LibraryKind kind = 0; kind < LIB__N; kind++) {
                Page* p        = app.wins.p[i]->tabs.p[k]->page;
                const Url* url = p && (due >> kind & 1) ? page_url(p) : NULL;
                if (url && str_starts(url->href, str_c(urls[kind])))
                    PG(page_call(p, refresh, &kind));
            }
}
