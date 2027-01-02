#include "kit.h"
#include "keydown.h"
#include "os.h"
#include "phones.h"
#include <stdio.h>

#define BUTTON_W 46.f
#define GLYPH 10.f

enum { BOTH, WIDE, NARROW };

static const struct {
    int cmd;
    const char* title;
    u8 where;
} items[] = {{CMD_FORWARD, "Forward", NARROW},
             {CMD_RELOAD, "Reload", NARROW},
             {CMD_BOOKMARK, "Keep This Page", NARROW},
             {0, NULL, NARROW},
             {CMD_NEW_TAB, "New Tab", BOTH},
             {CMD_NEW_WINDOW, "New Window", WIDE},
             {CMD_NEW_PRIVATE, "New Private Window", BOTH},
             {CMD_REOPEN, "Reopen Closed Tab", BOTH},
             {0, NULL, BOTH},
             {CMD_OPEN_FILE, "Open File\xE2\x80\xA6", WIDE},
             {CMD_SAVE_PAGE, "Save Page As\xE2\x80\xA6", BOTH},
             {CMD_SAVE_MARKDOWN, "Save Page as Markdown\xE2\x80\xA6", BOTH},
             {CMD_PAGE_MARKDOWN, "Copy Page as Markdown", BOTH},
             {CMD_TRANSLATE, "Translate Page", BOTH},
             {CMD_SHOW_ORIGINAL, "Show Original", BOTH},
             {CMD_PRINT, "Print\xE2\x80\xA6", BOTH},
             {CMD_PICTURE, "Picture of the Page\xE2\x80\xA6", BOTH},
             {CMD_SHARE, "Share\xE2\x80\xA6", BOTH},
             {CMD_PHONE_SEND, "Send Page to Phone", BOTH},
             {CMD_PHONE, "Connect a Phone", NARROW},
             {CMD_FIND, "Find on Page\xE2\x80\xA6", BOTH},
             {0, NULL, BOTH},
             {CMD_ZOOM_IN, "Zoom In", BOTH},
             {CMD_ZOOM_OUT, "Zoom Out", BOTH},
             {CMD_ZOOM_RESET, "Actual Size", BOTH},
             {CMD_FULLSCREEN, "Full Screen", WIDE},
             {CMD_FULL_PAGE, "Full Page View", WIDE},
             {0, NULL, BOTH},
             {CMD_SIDEBAR, "Show Sidebar", WIDE},
             {CMD_SIDEBAR_MODE, "Tabs in Sidebar", WIDE},
             {CMD_BOOKMARKS_BAR, "Show Bookmarks Bar", WIDE},
             {CMD_SPLIT, "Split View", WIDE},
             {CMD_READER, "Show Reader", BOTH},
             {CMD_STYLE_SITE, "Style This Site\xE2\x80\xA6", BOTH},
             {CMD_TIDY, "Tidy Up Tabs", BOTH},
             {CMD_INSPECT, "Inspect Page", WIDE},
             {0, NULL, BOTH},
             {CMD_HISTORY, "History", BOTH},
             {CMD_BOOKMARKS, "Bookmarks", BOTH},
             {CMD_DOWNLOADS, "Downloads", BOTH},
             {CMD_PASSWORDS, "Passwords", WIDE},
             {CMD_FILL_PASSWORD, "Fill Password", WIDE},
             {CMD_AUTOFILL, "Addresses and Cards", BOTH},
             {CMD_EXTENSIONS, "Extensions", BOTH},
             {CMD_IMPORT, "Import From Another Browser\xE2\x80\xA6", WIDE},
             {0, NULL, BOTH},
             {CMD_SETTINGS, "Settings", BOTH},
             {CMD_SHORTCUTS, "Keyboard Shortcuts", WIDE},
             {CMD_ABOUT, "About " APP_NAME, BOTH},
             {CMD_QUIT, "Exit", BOTH}};

/**
 * Tell how much of the upper right corner the buttons of the window take.
 * @param w (const Win*)
 * @return (f32) 0 where the system has its own, and in full screen
 */
f32 caption_width(const Win* w) {
    return app.own_frame && !w->framed && !w->fullscreen ? CAPTION_N * BUTTON_W : 0;
}

/**
 * Place the buttons, and the bar above pages beside a sidebar.
 * @param w (Win*)
 * @param g (Geom*)
 * @return (void)
 */
void caption_layout(Win* w, Geom* g) {
    f32 tall = win_side(w) ? CAPTION_H : g->strip_h, x = w->w - caption_width(w);
    for (int i = 0; i < CAPTION_N; i++)
        g->caption[i] =
            caption_width(w) > 0 ? (Rect){x + (f32)i * BUTTON_W, 0, BUTTON_W, tall} : (Rect){0};
}

/**
 * Return the button of the window at a point.
 * @param w (Win*)
 * @param x (f32)
 * @param y (f32)
 * @return (HitId) kind H_NONE when there is none
 */
HitId caption_hit(Win* w, f32 x, f32 y) {
    for (int i = 0; i < CAPTION_N; i++)
        if (in(w->g.caption[i], x, y))
            return (HitId){H_CAPTION, i};
    return (HitId){0, 0};
}

/**
 * Draw the sign on a button: a line, a square, two squares or a cross, one device pixel thick.
 * @param w (Win*)
 * @param c (Canvas*)
 * @param i (int) CaptionButton
 * @param r (Rect) of the button
 * @param k (Color)
 * @return (void)
 */
static void paint_sign(Win* w, Canvas* c, int i, Rect r, Color k) {
    f32 px  = MAX(1, roundf(w->dpr)) / w->dpr;
    Rect b  = {snap(r.x + (r.w - GLYPH) / 2, w->dpr), snap(r.y + (r.h - GLYPH) / 2, w->dpr), GLYPH,
               GLYPH};
    Paint p = paint_color(k);
    if (i == CAPTION_MIN)
        canvas_fill_rect(c, (Rect){b.x, snap(b.y + b.h / 2, w->dpr), b.w, px}, &p);
    else if (i == CAPTION_CLOSE)
        ui_icon(c, IC_CLOSE, b.x + b.w / 2, b.y + b.h / 2, 16, k);
    else if (!w->zoomed)
        ui_border(c, b, 1.5f, px, k);
    else {
        canvas_fill_rect(c, (Rect){b.x + 3, b.y, b.w - 4, px}, &p);
        canvas_fill_rect(c, (Rect){b.x + b.w - px, b.y + 1, px, b.h - 4}, &p);
        ui_border(c, (Rect){b.x, b.y + 2, b.w - 2, b.h - 2}, 1.5f, px, k);
    }
}

/**
 * Draw the buttons of the window.
 * @param w (Win*)
 * @param c (Canvas*)
 * @return (void)
 */
void caption_paint(Win* w, Canvas* c) {
    Theme t = chrome_theme(w);
    for (int i = 0; i < CAPTION_N; i++) {
        Rect r    = w->g.caption[i];
        bool over = hot(w, H_CAPTION, i), held = down(w, H_CAPTION, i);
        Color ink = over || w->key ? t.text : t.dim;
        if (rect_empty(r))
            continue;
        if (over && i == CAPTION_CLOSE) {
            Paint red = paint_color((Color){.77f, .17f, .11f, held ? .9f : 1});
            canvas_fill_rect(c, r, &red);
            ink = (Color){1, 1, 1, 1};
        } else if (over) {
            Paint p = paint_color(held ? t.press : t.hover);
            canvas_fill_rect(c, r, &p);
        }
        paint_sign(w, c, i, r, ink);
    }
}

/**
 * Append what a button of the window does.
 * @param w (Win*)
 * @param i (int) CaptionButton
 * @param out (Buf*)
 * @return (void)
 */
void caption_name(Win* w, int i, Buf* out) {
    buf_puts(out, i == CAPTION_MIN     ? tr_text(S("Minimize"))
                  : i == CAPTION_CLOSE ? tr_text(S("Close window"))
                  : w->zoomed          ? tr_text(S("Restore"))
                                       : tr_text(S("Maximize")));
}

/**
 * Show the main menu below its button and do what is chosen.
 * @param w (Win*)
 * @return (void)
 */
void caption_menu(Win* w) {
    MenuItem m[ARRAY_LEN(items)];
    char text[ARRAY_LEN(items)][80];
    int n            = 0;
    const bool phone = win_phone(w);
    for (size_t i = 0; i < ARRAY_LEN(items); i++) {
        if (items[i].where == (phone ? WIDE : NARROW))
            continue;
        m[n] = (MenuItem){0};
        if (!items[i].cmd) {
            n += n > 0 && m[n - 1].title;
            continue;
        }
        const char* key = app.touch ? "" : keys_label(items[i].cmd);
        snprintf(text[n], sizeof text[n], "%s%s%s",
                 phones_title(items[i].cmd, items[i].title, os_brand.mobile), *key ? "\t" : "",
                 key);
        m[n].title    = text[n];
        m[n].id       = items[i].cmd;
        m[n].disabled = !win_command_enabled(w, items[i].cmd, &m[n].checked);
        n++;
    }
    Rect r  = phone ? w->g.on[PH_MENU] : w->g.menu;
    int cmd = plat_menu(w, r.x, r.y + r.h + 2, m, n);
    if (cmd)
        win_command(w, cmd);
}
