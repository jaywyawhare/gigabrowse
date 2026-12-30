#include "keep_copy.h"
#include "keep_show.h"
#include "keep_ui.h"
#include "os.h"
#include <stdio.h>
#include <time.h>

static const CRule rules[] = {
    R(SEL(TAG(main), CLASS("kept")), D(max_width, PX(720)), D(padding, PX(0), PX(24), PX(96))),
    R(SEL(CLASS("sign")), D(display, KW(flex)), D(flex_wrap, KW(wrap)), D(align_items, KW(center)),
      D(gap, PX(6), PX(12)), D(margin, PX(20), PX(0), PX(36)), D(padding, PX(9), PX(10)),
      D(padding_inline_start, PX(14)), D(border_radius, PX(10)),
      D(background_color, LD(0xfff4d1, 0x3a321b)), D(font_size, PX(13)), D(line_height, PX(20))),
    R(SEL(CLASS("sign"), CHILD, TAG(b)), D(font_weight, NUM(650))),
    R(SEL(CLASS("sign"), CHILD, CLASS("says")), D(flex, NUM(1), NUM(1), PX(200)),
      D(color, LD(0x6b5a1e, 0xd9c98f))),
    R(SEL(CLASS("sign"), CHILD, CLASS("btn")), D(font_size, PX(13)), D(padding, PX(3), PX(12))),
    R(SEL(CLASS("text")), D(font_size, PX(17)), D(line_height, NUM(1.6)),
      D(overflow_wrap, KW(anywhere))),
    R(SEL(CLASS("text"), DESC, TAG(p)), D(margin, PX(0), PX(0), PX(18))),
    R(SEL(CLASS("text"), DESC, TAG(h2)), D(font_size, PX(22)), D(line_height, NUM(1.3)),
      D(font_weight, NUM(650)), D(color, KW(inherit)), D(margin, PX(34), PX(0), PX(10))),
    R(SEL(CLASS("text"), DESC, TAG(h3)), D(font_size, PX(19)), D(line_height, NUM(1.35)),
      D(font_weight, NUM(650)), D(margin, PX(28), PX(0), PX(8))),
    R(SEL(CLASS("text"), DESC, TAG(a)), D(color, LD(0x0a5fe0, 0x8ab8ff)),
      D(text_decoration, KW(underline)), D(text_underline_offset, PX(2))),
    R(SEL(CLASS("text"), DESC, TAG(blockquote)), D(margin, PX(0), PX(0), PX(18)), D(padding, PX(0)),
      D(padding_inline_start, PX(18)), D(border, PX(0), KW(solid), LD(0xd9d9df, 0x47474d)),
      D(border_inline_start_width, PX(3)), D(color, GREY)),
    R(SEL(CLASS("text"), DESC, TAG(ul), OR, CLASS("text"), DESC, TAG(ol)),
      D(margin, PX(0), PX(0), PX(18)), D(padding, PX(0)), D(padding_inline_start, PX(26))),
    R(SEL(CLASS("text"), DESC, TAG(li), CHILD, TAG(p)), D(margin, PX(0), PX(0), PX(6))),
    R(SEL(CLASS("text"), DESC, TAG(pre)), D(margin, PX(0), PX(0), PX(18)),
      D(padding, PX(12), PX(14)), D(border_radius, PX(8)), D(overflow, KW(auto)),
      D(background_color, LD(0xf4f4f6, 0x27272a)), D(overflow_wrap, KW(normal))),
    R(SEL(CLASS("text"), DESC, TAG(code)), D(font_size, PX(14))),
    R(SEL(CLASS("text"), DESC, TAG(hr)), D(border, NUM(0)), D(border_top, HAIR),
      D(margin, PX(28), PX(0))),
    R(SEL(CLASS("wide")), D(overflow, KW(auto))),
    R(SEL(CLASS("cells")), D(font_size, PX(14)), D(margin, PX(0), PX(0), PX(18))),
    R(SEL(CLASS("cells"), DESC, TAG(th), OR, CLASS("cells"), DESC, TAG(td)),
      D(padding, PX(6), PX(0)), D(padding_inline_end, PX(14)), D(border_bottom, HAIR),
      D(text_align, KW(start)), D(vertical_align, KW(top))),
    R(SEL(CLASS("mine")), D(margin, PX(0), PX(0), PX(28)), D(padding, PX(10), PX(14)),
      D(border_radius, PX(10)), D(background_color, LD(0xf4f4f6, 0x27272a)), D(font_size, PX(14)),
      D(white_space, KW(pre_wrap)), D(overflow_wrap, KW(anywhere))),
};

/**
 * Write a day and a time.
 * @param when (f64) wall_ms
 * @param out (Buf*)
 * @return (void)
 */
static void put_when(f64 when, Buf* out) {
    char day[80], at[16];
    struct tm tm = {0};
    os_local_time((time_t)(when / 1000), &tm);
    words_time(day, sizeof day, "%e %B %Y", &tm);
    clock_text(when, at);
    buf_printf(out, "%s, %s", day, at);
}

/**
 * Append the sign that this is a copy.
 * @param m (Element*)
 * @param x (const Keep*)
 * @param c (const KeepCopy*)
 * @return (void)
 */
static void put_sign(Element* m, const Keep* x, const KeepCopy* c) {
    Buf b         = {0};
    Element* sign = add(m, T_div, "sign");
    say(sign, T_b, NULL, S("Kept Copy"));
    buf_puts(&b, c->article ? tr_text(S("The article as it was on "))
                            : tr_text(S("The page as it was on ")));
    put_when(x->copied, &b);
    if (c->cut)
        buf_puts(&b, tr_text(S(". The page was longer")));
    say(sign, T_span, "says", buf_str(&b));
    link_to(sign, "btn alt", str_c(x->url), S("Open the Page"));
    buf_free(&b);
}

/**
 * Build about:kept.
 * @param q (const Query*) page: the name of the copy
 * @param o (Doc*)
 * @return (void)
 */
void page_kept(const Query* q, Doc* o) {
    const Keep* x = keeps_by_file(keeps_all(), id_of(query_get(q, "page")));
    KeepCopy c;
    if (!x || keep_shut(x) || !keep_copy_read(keeps_all(), x, &c)) {
        pages_message(o->page, o->d, S("No Kept Copy"),
                      S("There is no copy of this page any more."));
        return;
    }
    o->more      = rules;
    o->nmore     = ARRAY_LEN(rules);
    Element* m   = page_head(o, c.title.n ? c.title : str_c(x->url));
    Element* art = NULL;
    el_set(m, A_class, S("kept"));
    put_sign(m, x, &c);
    say(m, T_h1, NULL, c.title);
    Buf by = {0};
    buf_puts(&by, c.byline);
    buf_puts(&by, c.byline.n && c.date.n ? S(" \xC2\xB7 ") : S(""));
    buf_puts(&by, c.date);
    if (short_host(str_c(x->url)).n) {
        buf_puts(&by, by.n ? S(" \xC2\xB7 ") : S(""));
        buf_puts(&by, short_host(str_c(x->url)));
    }
    say(m, T_p, "dim", buf_str(&by));
    if (*x->note)
        say(m, T_div, "mine", str_c(x->note));
    art = add(m, T_article, "text");
    el_set(art, A_dir, S("auto"));
    markdown_show(art, c.text);
    buf_free(&by);
    keep_copy_free(&c);
}

/**
 * Append the settings about copies: whether they are made, how much room they take, and the way to
 * delete them.
 * @param p (Profile*)
 * @param o (Doc*)
 * @return (void)
 */
void kept_settings(Profile* p, Doc* o) {
    if (p->incognito)
        return;
    size_t n;
    Buf b = {0}, size = {0};
    size_text(&size, (i64)keep_copies_size(keeps_all(), &n));
    Element *s = setting(o, "Copies of kept pages"), *row = as_el(s->n.parent);
    el_set(row, A_id, S("copies"));
    if (n)
        buf_printf(
            &b,
            trn(n, "%zu copy on this computer, " STR_FMT, "%zu copies on this computer, " STR_FMT),
            n, STR_ARG(buf_str(&size)));
    say(as_el(row->n.first), T_span, "sub",
        n ? buf_str(&b) : S("The text and a small picture, for when a page is gone."));
    choice_at(s, "copies", "copies", 1, p->set.keep_copies, "On");
    choice_at(s, "copies", "copies", 0, !p->set.keep_copies, "Off");
    if (n)
        choice_at(s, "copies", "copies", 2, false, "Delete Copies");
    buf_free(&b);
    buf_free(&size);
}

/**
 * Do what the settings ask for about copies.
 * @param p (Profile*)
 * @param q (const Query*)
 * @return (void)
 */
void kept_action(Profile* p, const Query* q) {
    const Str v = query_get(q, "copies");
    if (!v.n)
        return;
    if (atoi(v.p) == 2)
        keep_copies_delete(keeps_all());
    else
        p->set.keep_copies = atoi(v.p) != 0;
    pages_touch(LIB_BOOKMARKS);
}
