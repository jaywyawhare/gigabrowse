#include "shell.h"
#include "unicode.h"
#include "mirror.h"
#include <math.h>

/**
 * Return the opaque color of a 0xRRGGBB value.
 * @param v (u32)
 * @return (Color)
 */
Color col_hex(u32 v) {
    return (Color){(f32)(v >> 16 & 255) / 255, (f32)(v >> 8 & 255) / 255, (f32)(v & 255) / 255, 1};
}

/**
 * Return c with its alpha multiplied by a.
 * @param c (Color)
 * @param a (f32)
 * @return (Color)
 */
Color col_a(Color c, f32 a) {
    c.a *= a;
    return c;
}

/**
 * Return the colors as designed, before theme_fit; accent has a default for when it is transparent.
 * @param dark (bool)
 * @param active (bool)
 * @param accent (Color)
 * @return (Theme)
 */
Theme ui_palette(bool dark, bool active, Color accent) {
    Color black = {0, 0, 0, 1}, white = {1, 1, 1, 1};
    Theme t = {.dark = dark};
    if (dark)
        t = (Theme){.dark       = true,
                    .bg         = col_hex(active ? 0x27282b : 0x2c2d30),
                    .tab        = col_hex(active ? 0x45464b : 0x3a3b3f),
                    .tab_edge   = col_a(white, .07f),
                    .text       = col_hex(0xf2f2f4),
                    .dim        = col_hex(0xa3a4aa),
                    .faint      = col_hex(0x74757b),
                    .hover      = col_a(white, .08f),
                    .press      = col_a(white, .14f),
                    .field      = col_hex(active ? 0x18191b : 0x202124),
                    .field_edge = col_a(white, .07f),
                    .field_hot  = col_hex(0x141517),
                    .line       = col_hex(0x111214),
                    .card       = col_hex(0x2f3034),
                    .card_edge  = col_a(white, .12f),
                    .shadow     = col_a(black, .5f),
                    .ok         = col_hex(0x5ac977),
                    .bad        = col_hex(0xff6b60),
                    .mark       = col_hex(0xf5b83d)};
    else
        t = (Theme){.dark       = false,
                    .bg         = col_hex(active ? 0xe6e7ea : 0xf1f1f3),
                    .tab        = col_hex(active ? 0xffffff : 0xfafafb),
                    .tab_edge   = col_a(black, .07f),
                    .text       = col_hex(0x1c1c1f),
                    .dim        = col_hex(0x63646b),
                    .faint      = col_hex(0x93949b),
                    .hover      = col_a(black, .06f),
                    .press      = col_a(black, .11f),
                    .field      = col_hex(active ? 0xffffff : 0xfafafb),
                    .field_edge = col_a(black, .09f),
                    .field_hot  = white,
                    .line       = col_hex(0xc9cace),
                    .card       = white,
                    .card_edge  = col_a(black, .12f),
                    .shadow     = col_a(black, .22f),
                    .ok         = col_hex(0x1f8a45),
                    .bad        = col_hex(0xc9342b),
                    .mark       = col_hex(0xe09a13)};
    if (!active) {
        t.text = col_a(t.text, .62f);
        t.dim  = col_a(t.dim, .7f);
    }
    t.accent = accent.a > 0 ? accent : col_hex(0x0a6cff);
    t.select = col_a(t.accent, dark ? .45f : .24f);
    if (app.more_contrast)
        theme_edges(&t);
    return t;
}

/**
 * Return the colors for what floats over pages.
 * @param dark (bool)
 * @param active (bool)
 * @param accent (Color)
 * @return (Theme)
 */
Theme ui_theme(bool dark, bool active, Color accent) {
    Theme t = ui_palette(dark, active, accent);
    theme_fit(&t, t.card, false);
    return t;
}

static const struct {
    const char *stroke, *fill;
} icons[IC__N] = {
    [IC_BACK]    = {"M13 8H3.2M7.4 3.6L3 8l4.4 4.4", 0},
    [IC_FORWARD] = {"M3 8h9.8M8.6 3.6L13 8l-4.4 4.4", 0},
    [IC_RELOAD]  = {"M13.1 8.6A5.2 5.2 0 1 1 11.9 4.6L13.2 6M13.3 2.7V6H10", 0},
    [IC_STOP]    = {"M4 4l8 8M12 4l-8 8", 0},
    [IC_PLUS]    = {"M8 3v10M3 8h10", 0},
    [IC_CLOSE]   = {"M4.6 4.6l6.8 6.8M11.4 4.6l-6.8 6.8", 0},
    [IC_LOCK]    = {"M5.4 7V5.2a2.6 2.6 0 0 1 5.2 0V7",
                    "M4.9 6.7h6.2a1.4 1.4 0 0 1 1.4 1.4v3.9a1.4 1.4 0 0 1-1.4 1.4H4.9a1.4 1.4 0 0 "
                    "1-1.4-1.4V8.1a1.4 1.4 0 0 1 1.4-1.4z"},
    [IC_UNLOCK]  = {"M5.4 7V4.6a2.6 2.6 0 0 1 5-1M4.9 7h6.2a1.2 1.2 0 0 1 1.2 1.2v3.8a1.2 1.2 0 0 "
                    "1-1.2 1.2H4.9a1.2 1.2 0 0 1-1.2-1.2V8.2A1.2 1.2 0 0 1 4.9 7z",
                    0},
    [IC_WARN] = {"M8 2.6l5.9 10.6H2.1zM8 6.6v3", "M8 10.7a.85.85 0 1 1 0 1.7.85.85 0 0 1 0-1.7z"},
    [IC_GLOBE] =
        {"M8 2.2a5.8 5.8 0 1 1 0 11.6A5.8 5.8 0 0 1 8 2.2zM2.3 8h11.4M8 2.2c1.6 1.6 2.4 3.6 2.4 "
         "5.8S9.6 12.200 8 13.8C6.400 12.200 5.600 10.200 5.600 8S6.400 3.800 8 2.200z",
         0},
    [IC_SEARCH] =
        {"M7 2.600a4.400 4.400 0 1 1 0 8.800 4.400 4.400 0 0 1 0-8.800zM10.300 10.300l3.200 3.200",
         0},
    [IC_STAR]      = {"M8 2.300l1.700 3.550 3.900.52-2.850 2.700.7 3.870L8 11.070l-3.450 "
                      "1.870.7-3.870L2.400 6.370l3.900-.52z",
                      0},
    [IC_STAR_FULL] = {"M8 2.300l1.700 3.550 3.900.52-2.850 2.700.7 3.870L8 11.070l-3.450 "
                      "1.870.7-3.870L2.400 6.370l3.900-.52z",
                      "M8 2.300l1.700 3.550 3.900.52-2.850 2.700.7 3.870L8 11.070l-3.450 "
                      "1.870.7-3.870L2.400 6.370l3.900-.52z"},
    [IC_DOWNLOAD]  = {"M8 2.600v7.200M4.900 6.900L8 10l3.100-3.100M3 13.200h10", 0},
    [IC_CLOCK] = {"M8 2.200a5.8 5.8 0 1 1 0 11.6A5.8 5.8 0 0 1 8 2.200zM8 4.900V8l2.200 1.500", 0},
    [IC_UP]    = {"M4 10l4-4 4 4", 0},
    [IC_DOWN]  = {"M4 6l4 4 4-4", 0},
    [IC_FILE]  = {"M4.700 2.200h4.300L12.300 5.500v7.100a1.200 1.200 0 0 1-1.200 1.200H4.900a1.200 "
                  "1.200 0 0 1-1.200-1.200V3.400a1.200 1.200 0 0 1 1-1.200zM9 2.300v3.300h3.300",
                  0},
    [IC_FOLDER] =
        {"M2.300 4.600a1.200 1.200 0 0 1 1.200-1.200h2.600l1.500 1.600h4.900a1.200 1.200 0 0 1 "
         "1.200 1.200v5.200a1.200 1.200 0 0 1-1.200 1.200h-9a1.200 1.200 0 0 1-1.200-1.200z",
         0},
    [IC_TAB]   = {"M3.800 3.200h8.400a1.500 1.500 0 0 1 1.500 1.500v6.600a1.500 1.500 0 0 1-1.500 "
                  "1.500H3.800a1.500 1.500 0 0 1-1.500-1.500V4.700a1.500 1.500 0 0 1 "
                  "1.500-1.500zM2.400 6.200h11.200",
                  0},
    [IC_MORE]  = {"M4 4.500L7.500 8 4 11.500M8.700 4.500L12.200 8l-3.500 3.500", 0},
    [IC_INFO]  = {"M8 2.200a5.8 5.8 0 1 1 0 11.6A5.8 5.8 0 0 1 8 2.200zM8 7.400v3.400",
                  "M8 4.500a.85.85 0 1 1 0 1.7.85.85 0 0 1 0-1.7z"},
    [IC_CHECK] = {"M3.500 8.600l3 3 6-7", 0},
    [IC_ARROW_UPLEFT] = {"M11.800 11.800L4.500 4.500M4.500 10V4.500H10", 0},
    [IC_SIDEBAR] = {"M3.800 3h8.400a1.600 1.600 0 0 1 1.600 1.600v6.800a1.600 1.600 0 0 1-1.600 "
                    "1.600H3.800a1.600 1.600 0 0 1-1.600-1.600V4.600a1.600 1.600 0 0 1 "
                    "1.600-1.600zM6.400 3.100v9.800",
                    0},
    [IC_SHIELD]  = {"M8 2.200l4.800 1.700v3.700c0 3-2 5.200-4.800 6.200-2.800-1-4.800-3.200-4.800-"
                    "6.200V3.900zM5.900 7.900l1.500 1.500 2.800-3",
                    0},
    [IC_SHIELD_OFF] =
        {"M8 2.200l4.800 1.700v3.700c0 3-2 5.200-4.800 6.200-2.800-1-4.800-3.200-4.800-"
         "6.200V3.900zM2.600 2.600l10.800 10.800",
         0},
    [IC_PIN]    = {"M5.800 2.400h4.400M6.400 2.600v3.800L4.300 9.200h7.400L9.600 6.400V2.600M8 "
                   "9.300v4.500",
                   0},
    [IC_SPLIT]  = {"M3.800 3h8.400a1.600 1.600 0 0 1 1.600 1.600v6.800a1.600 1.600 0 0 1-1.600 "
                   "1.600H3.800a1.600 1.600 0 0 1-1.600-1.600V4.600a1.600 1.600 0 0 1 "
                   "1.600-1.600zM8 3.100v9.800",
                   0},
    [IC_EXPAND] = {"M9.300 3h3.700v3.700M12.800 3.200L9 7M6.700 13H3V9.300M3.200 12.800L7 9", 0},
    [IC_FEED] =
        {"M2.300 4.600a1.200 1.200 0 0 1 1.200-1.200h2.600l1.500 1.600h4.900a1.200 1.200 0 0 1 "
         "1.200 1.200v5.200a1.200 1.200 0 0 1-1.200 1.200h-9a1.200 1.200 0 0 "
         "1-1.200-1.200zM5.900 8.900a1.700 1.700 0 0 1 1.700 1.700M5.900 6.900a3.700 "
         "3.700 0 0 1 3.700 3.700",
         0},
    [IC_PLAY] =
        {0,
         "M4.6 2.900a.8.8 0 0 1 1.200-.7l8 5.100a.8.8 0 0 1 0 1.400l-8 5.100a.8.8 0 0 1-1.200-.7z"},
    [IC_PAUSE]    = {0, "M4 2.800h2.600v10.400H4zM9.400 2.800H12v10.400H9.400z"},
    [IC_PIP]      = {"M7 12.600H3.400a1.200 1.200 0 0 1-1.200-1.200V4.600a1.200 1.200 0 0 1 "
                     "1.200-1.200h9.200a1.200 1.200 0 0 1 1.200 1.200v2.200",
                     "M9 8.900h5.200v4H9z"},
    [IC_PIP_BACK] = {"M13.800 9.400v2a1.200 1.200 0 0 1-1.200 1.200H3.400a1.200 1.200 0 0 "
                     "1-1.200-1.200V4.600a1.200 1.200 0 0 1 1.200-1.200h3.400M9.600 "
                     "3.400H13.800M13.800 3.400v4M13.500 3.700L8.400 8.800",
                     0},
    [IC_READER]   = {"M3 3.600h10M3 6.533h10M3 9.467h10M3 12.400h6", 0},
    [IC_COMMAND]  = {"M3.600 4.600L7 8l-3.400 3.400M8.400 11.600h4.200", 0},
    [IC_MENU]     = {"M2.700 4.500h10.600M2.700 8h10.600M2.700 11.500h10.600", 0},
    [IC_COPY]  = {"M6.700 5.600h5.200a1.300 1.300 0 0 1 1.300 1.300v5.200a1.300 1.300 0 0 1-1.300 "
                  "1.300H6.700a1.300 1.300 0 0 1-1.300-1.300V6.900a1.300 1.300 0 0 1 "
                  "1.300-1.300zM10.500 2.700H4.100a1.400 1.400 0 0 0-1.400 1.400v6.400",
                  0},
    [IC_MINUS] = {"M3 8h10", 0},
    [IC_MASK] =
        {"M8 5.900C6.300 4.500 4.200 4.200 2.100 5c-.3 4 1.200 6.700 3.500 6.700 1.400 0 "
         "1.700-1.300 2.400-1.300s1 1.300 2.400 1.300c2.300 0 3.800-2.700 3.500-6.700-2.100-.8-"
         "4.200-.5-5.900.9zM5 7.900h1M10 7.900h1",
         0},
    [IC_HOME]   = {"M2.800 7.600L8 3l5.200 4.600M4.200 6.600v6.200h7.600V6.600M6.700 "
                   "12.800V9.500h2.600v3.300",
                   0},
    [IC_WORK]   = {"M3.400 5.400h9.200a1 1 0 0 1 1 1v5.400a1 1 0 0 1-1 1H3.400a1 1 0 0 "
                   "1-1-1V6.400a1 1 0 0 1 1-1zM5.900 5.300V4.100a1 1 0 0 1 1-1h2.200a1 1 0 0 1 1 "
                   "1v1.200M2.500 8.800h11",
                   0},
    [IC_STUDY]  = {"M8 3.600l6 2.800-6 2.800-6-2.800zM4.400 7.700v2.900c1 1 2.200 1.500 3.600 "
                   "1.500s2.600-.5 3.600-1.500V7.700M14 6.500v3.300",
                   0},
    [IC_BOOK]   = {"M8 4.400C6.600 3.400 4.800 3.100 2.600 3.200v8.900c2.200-.1 4 .2 5.400 1.200 "
                   "1.400-1 3.200-1.300 5.400-1.200V3.200C11.200 3.100 9.400 3.400 8 4.400zM8 "
                   "4.500v8.700",
                   0},
    [IC_CART]   = {"M1.900 3h1.700l1.700 7.300h6.600l1.500-5.300H4.100M6.200 12.300a.7.7 0 1 0 "
                   ".01 0zM11 12.300a.7.7 0 1 0 .01 0z",
                   0},
    [IC_MUSIC]  = {"M6.200 11.700V3.900l6.400-1.200v7.800M6.200 11.700a1.800 1.500 0 1 1-3.600 0 "
                   "1.800 1.500 0 0 1 3.600 0zM12.600 10.500a1.800 1.500 0 1 1-3.600 0 1.800 1.500 "
                   "0 0 1 3.600 0z",
                   0},
    [IC_TRAVEL] = {"M13.600 2.400L2.400 6.900l4.400 1.900 2 4.600zM13.400 2.600L6.900 8.700", 0},
    [IC_CODE]   = {"M5.200 4.400L1.800 8l3.400 3.600M10.800 4.400L14.200 8l-3.400 3.600M9 3.400L7 "
                   "12.600",
                   0},
    [IC_HEART]  = {"M8 13.200C4.600 10.700 2.400 8.700 2.400 6.200A2.900 2.900 0 0 1 8 5.100a2.900 "
                   "2.900 0 0 1 5.600 1.100c0 2.500-2.200 4.500-5.600 7z",
                   0},
    [IC_ART] = {"M8 2.600a5.400 5.400 0 1 0 0 10.800c1 0 1.400-.7 1.100-1.500-.4-1 .2-1.900 "
                "1.300-1.900h1.300c1 0 1.700-.8 1.700-1.900C13.400 4.900 11 2.600 8 2.600zM5.200 "
                "8h.01M6.600 5.500h.01M9.500 5.500h.01",
                0},
    [IC_GAME] =
        {"M5 4.800h6a3.200 3.200 0 0 1 3.200 3.200v1.700a1.900 1.900 0 0 1-3.400 "
         "1.200L9.900 9.800H6.100l-.9 1.100a1.900 1.900 0 0 1-3.400-1.200V8A3.200 3.200 0 0 "
         "1 5 4.800zM5.300 6.400v2M4.300 7.400h2M10.800 7.400h.01",
         0},
    [IC_LEAF] = {"M3 13c.4-2.400 1.800-4.600 4.600-6.200M4 10.600C2.400 5.800 6.400 3 13.200 "
                 "3c.3 6.300-2.600 10.400-7 9.600-.9-.2-1.700-.8-2.200-2z",
                 0},
    [IC_PLACE] =
        {"M8 13.800C5.200 10.700 3.700 8.500 3.700 6.500a4.300 4.300 0 0 1 8.600 0c0 2-1.500 "
         "4.200-4.300 7.300zM8 5a1.500 1.500 0 1 1 0 3 1.500 1.500 0 0 1 0-3z",
         0},
    [IC_BELL] =
        {"M3.300 11.300c1-1 1.300-2 1.300-4.400a3.400 3.400 0 0 1 6.800 0c0 2.400.3 3.400 1.300 "
         "4.400zM6.700 13.400a1.500 1.500 0 0 0 2.600 0",
         0},
    [IC_CAMERA] =
        {"M3.400 4.400h5.400a1.200 1.200 0 0 1 1.200 1.200v4.800a1.200 1.200 0 0 1-1.200 "
         "1.200H3.400a1.200 1.200 0 0 1-1.200-1.200V5.600a1.200 1.200 0 0 1 1.200-1.200zM10 "
         "7.200l3.800-2v5.600l-3.800-2",
         0},
    [IC_MICROPHONE] = {"M8 2.300a2 2 0 0 1 2 2v3.200a2 2 0 0 1-4 0V4.300a2 2 0 0 1 2-2zM3.900 "
                       "7.400a4.100 4.100 0 0 0 8.200 0M8 11.500v2.200",
                       0},
    [IC_WINDOWS] =
        {"M3.600 5.800h5.800a1.200 1.200 0 0 1 1.200 1.200v4.800a1.200 1.200 0 0 1-1.200 "
         "1.200H3.600a1.200 1.200 0 0 1-1.200-1.200V7a1.200 1.200 0 0 1 1.200-1.200zM5.600 "
         "3h6.800a1.200 1.200 0 0 1 1.200 1.200v5.600",
         0},
    [IC_SOUND] =
        {"M2.600 6.300h2.200L8 3.600v8.800L4.800 9.700H2.600zM10.300 6.200a2.600 2.600 0 0 1 0 "
         "3.600M12 4.500a5 5 0 0 1 0 7",
         0},
    [IC_COOKIE] = {"M8.200 2.300a2.200 2.200 0 0 0 2.700 2.700 2.200 2.200 0 0 0 2.800 2.600A5.750 "
                   "5.750 0 1 1 8.200 2.300z",
                   "M6 5.900a.9.9 0 1 1 0 1.800.9.9 0 0 1 0-1.800zM9.700 9.200a.9.9 0 1 1 0 "
                   "1.800.9.9 0 0 1 0-1.800zM5.900 10a.8.8 0 1 1 0 1.600.8.8 0 0 1 0-1.600z"},
    [IC_KEY]    = {"M5.300 7.200a3.100 3.100 0 1 0 0 6.200 3.100 3.100 0 0 0 0-6.200zM7.500 "
                   "8.100l5.300-5.300M10.300 5.300l2.200 2.200",
                   0},
    [IC_PERSON] = {"M8 2.700a2.700 2.700 0 1 0 0 5.400 2.700 2.700 0 0 0 0-5.400zM2.900 "
                   "13.400c.4-2.300 2.400-3.700 5.100-3.700s4.700 1.400 5.100 3.700",
                   0},
    [IC_CARD]   = {"M3.300 3.500h9.400a1.300 1.300 0 0 1 1.300 1.300v6.400a1.300 1.300 0 0 1-1.300 "
                   "1.300H3.300A1.300 1.300 0 0 1 2 11.200V4.800a1.300 1.300 0 0 1 1.300-1.300zM2 "
                   "6.500h12M4.500 10h2.500",
                   0},
    [IC_SLIDERS] =
        {"M2.500 5h6.200M12 5h1.500M2.500 11h1.500M7.300 11h6.200M10.350 3.350a1.650 "
         "1.650 0 1 1 0 3.300 1.650 1.650 0 0 1 0-3.300zM5.650 9.350a1.650 1.650 0 1 1 0 "
         "3.300 1.650 1.650 0 0 1 0-3.300z",
         0},
    [IC_SUN] =
        {"M8 5.400a2.600 2.600 0 1 1 0 5.200 2.600 2.600 0 0 1 0-5.200zM8 1.900v1.300M8 "
         "12.800v1.300M1.900 8h1.300M12.800 8h1.300M3.700 3.700l.9.9M11.400 11.400l.9.9M3.700 "
         "12.300l.9-.9M11.400 4.600l.9-.9",
         0},
    [IC_MOON] = {"M13.200 9.400A5.600 5.600 0 1 1 6.600 2.800a4.500 4.500 0 0 0 6.600 6.600z", 0},
    [IC_HALF] = {"M8 2.200a5.800 5.800 0 1 1 0 11.600A5.800 5.800 0 0 1 8 2.200z",
                 "M8 2.200a5.800 5.800 0 0 1 0 11.600z"},
    [IC_TRASH] =
        {"M3 4.600h10M6.200 4.500V3.200h3.600v1.300M4.300 4.700l.6 8.500h6.200l.6-8.500M6.800 "
         "7.200v3.600M9.200 7.200v3.600",
         0},
    [IC_UNDO] =
        {"M5.600 3.400L2.800 6.200l2.800 2.800M3 6.200h6.500a3.300 3.300 0 0 1 0 6.600H6.500", 0},
    [IC_LINK] = {"M6.600 9.400l2.800-2.800M7.300 4.700l1.400-1.400a2.830 2.830 0 0 1 4 4l-1.400 "
                 "1.400M8.700 11.300l-1.400 1.400a2.830 2.830 0 0 1-4-4l1.400-1.400",
                 0},
    [IC_PRINT] =
        {"M4.800 6V2.600h6.400V6M4.800 11.400H3.600a1.200 1.200 0 0 1-1.200-1.200V7.200A1.200 "
         "1.200 0 0 1 3.600 6h8.800a1.200 1.200 0 0 1 1.200 1.200v3a1.200 1.200 0 0 1-1.200 "
         "1.200h-1.200M4.800 9.400h6.400v4H4.800z",
         0},
    [IC_SHARE] = {"M8 9.800V2.600M5.200 5.200L8 2.500l2.800 2.700M5 7.400H3.800v6h8.400v-6H11", 0},
    [IC_PICTURE] =
        {"M3.400 3.200h9.200a1.200 1.200 0 0 1 1.200 1.200v7.200a1.200 1.200 0 0 1-1.200 "
         "1.200H3.400a1.200 1.200 0 0 1-1.200-1.200V4.400a1.200 1.200 0 0 1 "
         "1.200-1.200zM2.400 11l3.400-3.400 3 3 1.900-1.900 3 2.800M10.600 6.200h.01",
         0},
    [IC_PEN] = {"M10.600 3L13 5.400l-7.400 7.400-3 .6.6-3zM9 4.600L11.400 7", 0},
    [IC_KEYBOARD] =
        {"M3.200 4.200h9.600a1.200 1.200 0 0 1 1.200 1.200v5.200a1.200 1.200 0 0 1-1.200 "
         "1.200H3.200A1.200 1.200 0 0 1 2 10.600V5.400a1.200 1.200 0 0 1 1.200-1.200zM4.600 "
         "6.800h.01M6.900 6.800h.01M9.200 6.800h.01M11.500 6.800h.01M5.400 9.400h5.200",
         0},
    [IC_TEXT] =
        {"M1.900 12.200L5.400 3.600l3.500 8.600M3 9.500h4.800M13.900 8v4.200M13.900 10.100a2 2 0 "
         "1 1-4 0 2 2 0 0 1 4 0z",
         0},
    [IC_ZOOM_IN]  = {"M7 2.600a4.400 4.400 0 1 1 0 8.800 4.400 4.400 0 0 1 0-8.800zM10.300 "
                     "10.300l3.200 3.200M5.200 7h3.600M7 5.200v3.600",
                     0},
    [IC_ZOOM_OUT] = {"M7 2.600a4.400 4.400 0 1 1 0 8.800 4.400 4.400 0 0 1 0-8.800zM10.300 "
                     "10.300l3.200 3.200M5.200 7h3.600",
                     0},
    [IC_ARCHIVE]  = {"M2.600 3.400h10.800v2.800H2.600zM3.400 6.200v6.400h9.200V6.200M6.500 8.800h3",
                     0},
    [IC_EYE_OFF] =
        {"M1.800 8C3.300 5.300 5.500 4 8 4s4.700 1.300 6.200 4c-1.500 2.700-3.700 4-6.200 "
         "4S3.300 10.700 1.800 8zM3.200 12.800l9.600-9.600",
         0},
    [IC_SWAP] =
        {"M3 5.600h9.600M10 3l2.700 2.600L10 8.200M13 10.400H3.400M6 7.800l-2.700 2.600L6 13", 0},
    [IC_OUT] =
        {"M9.400 3H13v3.600M12.800 3.200L7.600 8.400M11.600 9.400v2.400a1.200 1.200 0 0 1-1.200 "
         "1.200H4.200A1.200 1.200 0 0 1 3 11.800V5.600a1.200 1.200 0 0 1 1.200-1.200h2.400",
         0},
    [IC_TIDY]  = {"M7 3l1.300 3.700L12 8 8.300 9.300 7 13 5.700 9.300 2 8l3.700-1.300zM12.400 "
                  "2.400v2.400M11.200 3.600h2.400",
                  0},
    [IC_POWER] = {"M8 2.600v5M5 4.200a5 5 0 1 0 6 0", 0},
    [IC_BOLT]  = {"M8.800 2.200L3.600 9h4L7 13.800 12.400 7H8.300z", 0},
    [IC_LAYERS] =
        {"M8 2.600l5.800 3-5.800 3-5.800-3zM2.600 8.400L8 11.200l5.400-2.800M2.600 11L8 13.800 "
         "13.400 11",
         0},
    [IC_SYNC] =
        {"M3 7a5.200 5.200 0 0 1 9.300-2l1.100 1.200M13.500 3v3.300h-3.300M13 9a5.200 5.200 0 0 "
         "1-9.300 2L2.600 9.800M2.500 13V9.700h3.300",
         0},
    [IC_MARKDOWN] = {"M2.200 11V5l2.900 3.200L8 5v6M12 5v5.600M9.900 8.600l2.100 2.200 2.100-2.200",
                     0},
};

/**
 * Return the strokes of an icon as SVG path data.
 * @param ic (Icon)
 * @return (Str)
 */
Str ui_icon_path(Icon ic) { return str_c(icons[ic].stroke); }

/**
 * Return the filled part of an icon as SVG path data on a 16 by 16 grid.
 * @param ic (Icon)
 * @return (Str) empty when it has none
 */
Str ui_icon_fill(Icon ic) { return icons[ic].fill ? str_c(icons[ic].fill) : S(""); }

/**
 * Tell whether an icon is a shape on nothing that a ground of its own tone would swallow.
 * @param s (const Surface*)
 * @return (int) -1 for a dark shape, 1 for a light one, 0 for the others
 */
int ui_icon_tone(const Surface* s) {
    if (!s)
        return 0;
    u64 light = 0, solid = 0, all = 0;
    int step = MAX(1, MAX(s->w, s->h) / 16);
    for (int y = step / 2; y < s->h; y += step)
        for (int x = step / 2; x < s->w; x += step) {
            u32 p = s->px[(size_t)y * (size_t)s->stride + (size_t)x];
            light += ((p >> 16 & 255) * 3 + (p >> 8 & 255) * 6 + (p & 255)) / 10;
            solid += p >> 24;
            all += 255;
        }
    if (!solid || solid >= all / 10 * 9)
        return 0;
    return light < solid / 4 ? -1 : light > solid / 100 * 85;
}

/**
 * Draw an icon of size points centred on cx, cy.
 * @param c (Canvas*)
 * @param ic (Icon)
 * @param cx (f32)
 * @param cy (f32)
 * @param size (f32)
 * @param col (Color)
 * @return (void)
 */
void ui_icon(Canvas* c, Icon ic, f32 cx, f32 cy, f32 size, Color col) {
    static Path cache[IC__N][2];
    static bool done[IC__N];
    if (!done[ic]) {
        done[ic] = true;
        if (icons[ic].stroke)
            path_svg(&cache[ic][0], str_c(icons[ic].stroke));
        if (icons[ic].fill)
            path_svg(&cache[ic][1], str_c(icons[ic].fill));
    }
    f32 k   = size / 16;
    Paint p = paint_color(col);
    canvas_save(c);
    if (ic != IC_BACK && ic != IC_FORWARD && ic != IC_SIDEBAR && ic != IC_ARROW_UPLEFT &&
        ic != IC_UNDO && ic != IC_OUT)
        mirror_upright(c, (Rect){cx - size / 2, cy - size / 2, size, size});
    canvas_concat(c, (Mat){k, 0, 0, k, cx - size / 2, cy - size / 2});
    bool layered = col.a < 1 && icons[ic].stroke && icons[ic].fill;
    if (layered) {
        p.color.a = 1;
        canvas_push_layer(c, (Rect){0, 0, 16, 16}, col.a, BLEND_SRC_OVER, NULL, 0);
    }
    if (icons[ic].stroke)
        canvas_stroke_path(
            c, &cache[ic][0],
            &(Stroke){.width = 1.45f, .miter = 4, .cap = CAP_ROUND, .join = JOIN_ROUND}, &p);
    if (icons[ic].fill)
        canvas_fill_path(c, &cache[ic][1], false, &p);
    if (layered)
        canvas_pop_layer(c);
    canvas_restore(c);
}

/**
 * Return a text style in the size that the user has chosen for the interface.
 * @param st (TextStyle)
 * @return (TextStyle)
 */
static TextStyle sized(TextStyle st) {
    static const f32 scale[] = {.92f, 1, 1.2f};
    st.size *= scale[MIN(app.prof.set.text, ARRAY_LEN(scale) - 1)];
    return st;
}

/**
 * Return the fonts for a text style, cached for the life of the process.
 * @param st (TextStyle)
 * @return (FontStack*)
 */
static FontStack* stack_for(TextStyle st) {
    static FontSet* fs;

    static struct {
        TextStyle k;
        FontStack* s;
    } cache[64];

    static int n;
    for (int i = 0; i < n; i++)
        if (cache[i].k.size == st.size && cache[i].k.weight == st.weight &&
            cache[i].k.mono == st.mono)
            return cache[i].s;
    if (!fs) {
        text_init();
        fs = fontset_new();
    }
    Atom fam[2]  = {st.mono ? ATOM("ui-monospace") : ATOM("system-ui"),
                    st.mono ? ATOM("monospace") : ATOM("sans-serif")};
    FontStack* s = fontstack_get(
        fs,
        &(FontDesc){
            .families = fam, .nfamilies = 2, .size = st.size, .weight = st.weight, .stretch = 100});
    if (n < (int)ARRAY_LEN(cache)) {
        cache[n].k   = st;
        cache[n++].s = s;
    }
    return s;
}

/**
 * Tell whether a text may have letters that are written from right to left.
 * @param s (Str)
 * @return (bool) false for all others, quickly
 */
static bool may_be_rtl(Str s) {
    for (size_t i = 0; i < s.n; i++) {
        u8 b = (u8)s.p[i];
        if ((b >= 0xD6 && b <= 0xDF) || b == 0xEF || b == 0xF0 ||
            (b == 0xE0 && i + 1 < s.n && (u8)s.p[i + 1] < 0xA4))
            return true;
    }
    return false;
}

/**
 * Tell whether a line of text as a whole goes from right to left, as its first letter does.
 * @param s (Str)
 * @return (bool)
 */
static bool is_rtl(Str s) {
    if (!may_be_rtl(s))
        return false;
    Arena a   = {0};
    bool back = uc_bidi_levels(s, -1, arena_alloc(&a, s.n + 1)) & 1;
    arena_free(&a);
    return back;
}

/**
 * Turn the runs of a line, which are in the order of the text, into the order they are seen in.
 * @param r (ShapedRun*)
 * @param n (int)
 * @return (void)
 */
static void visual_order(ShapedRun* r, int n) {
    int top = 0;
    for (int i = 0; i < n; i++)
        top = MAX(top, r[i].level);
    for (int level = top; level > 0; level--)
        for (int i = 0; i < n; i++) {
            int from = i;
            while (i < n && r[i].level >= level)
                i++;
            for (int p = from, q = i - 1; p < q; p++, q--) {
                ShapedRun t = r[p];
                r[p]        = r[q];
                r[q]        = t;
            }
        }
}

/**
 * Shape a line of text into the arena, its runs from left to right.
 * @param s (Str)
 * @param st (TextStyle)
 * @param a (Arena*)
 * @param n (int*) gets the number of runs
 * @return (ShapedRun*)
 */
static ShapedRun* shape(Str s, TextStyle st, Arena* a, int* n) {
    if (!may_be_rtl(s))
        return text_shape(stack_for(st), s, &(ShapeOpts){0}, a, n);
    VEC(ShapedRun) all = {0};
    u8* level          = arena_alloc(a, s.n + 1);
    uc_bidi_levels(s, -1, level);
    for (size_t i = 0, end; i < s.n; i = end) {
        int got = 0;
        for (end = i + 1; end < s.n && level[end] == level[i];)
            end++;
        ShapeOpts o  = {.rtl = level[i] & 1};
        ShapedRun* r = text_shape(stack_for(st), str_sub(s, i, end), &o, a, &got);

        for (int k = 0; k < got; k++) {
            ShapedRun* x = &r[o.rtl ? got - 1 - k : k];
            x->level     = level[i];
            x->start += (u32)i;
            x->end += (u32)i;
            for (int g = 0; g < x->n; g++)
                x->g[g].cluster += (u32)i;
            vec_push(&all, *x);
        }
    }
    visual_order(all.p, (int)all.n);
    *n             = (int)all.n;
    ShapedRun* out = arena_array(a, ShapedRun, all.n + 1);
    if (all.n)
        memcpy(out, all.p, all.n * sizeof *out);
    vec_free(&all);
    return out;
}

/**
 * Return the width of a line of text.
 * @param s (Str)
 * @param st (TextStyle)
 * @return (f32)
 */
f32 ui_text_w(Str s, TextStyle st) {
    st = sized(st);
    s  = tr_text(s);
    if (!may_be_rtl(s))
        return s.n ? text_width(stack_for(st), s, &(ShapeOpts){0}) : 0;
    Arena a            = {0};
    int n              = 0;
    const ShapedRun* r = shape(s, st, &a, &n);
    f32 w              = 0;
    for (int i = 0; i < n; i++)
        w += r[i].width;
    arena_free(&a);
    return w;
}

/**
 * Draw a line of text centred vertically in box, TX_ flags aligning it; return its width.
 * @param c (Canvas*)
 * @param box (Rect)
 * @param s (Str)
 * @param st (TextStyle)
 * @param col (Color)
 * @param flags (int)
 * @return (f32)
 */
f32 ui_text(Canvas* c, Rect box, Str s, TextStyle st, Color col, int flags) {
    if (!s.n || rect_empty(box))
        return 0;
    st           = sized(st);
    s            = str_cut(tr_text(s), 2048);
    Arena a      = {0};
    int n        = 0;
    ShapedRun* r = shape(s, st, &a, &n);
    f32 w        = 0;
    for (int i = 0; i < n; i++)
        w += r[i].width;
    FontMetrics m = font_metrics(fontstack_primary(stack_for(st)), st.size);
    f32 px        = canvas_transform(c).d;
    bool turned   = canvas_transform(c).a < 0;
    if (turned && !(flags & TX_CENTER))
        flags ^= TX_RIGHT;
    if (!(px > 0))
        px = 1;
    f32 x = box.x, base = box.y + (box.h + (m.cap_height > 0 ? m.cap_height : st.size * .7f)) / 2;
    base      = roundf(base * px) / px;
    bool over = w > box.w + .5f;
    if (!over && (flags & TX_CENTER))
        x += (box.w - w) / 2;
    else if (!over && (flags & TX_RIGHT))
        x += box.w - w;
    x                 = roundf(x * px) / px;
    Paint p           = paint_color(col);
    GradStop stops[2] = {{0, col}, {1, col_a(col, 0)}};
    canvas_save(c);
    mirror_upright(c, box);
    if (over) {
        bool back = is_rtl(s);
        x += back ? box.w - w : 0;
        canvas_clip_rect(c, box);
        if (!(flags & TX_CLIP)) {
            f32 fade = MIN(22, box.w / 2);
            p        = (Paint){.kind   = PAINT_LINEAR,
                               .p0     = {back ? box.x + fade : box.x + box.w - fade, 0},
                               .p1     = {back ? box.x : box.x + box.w, 0},
                               .stops  = stops,
                               .nstops = 2,
                               .xf     = MAT_ID};
        }
    }
    for (int i = 0; i < n; i++) {
        GlyphPos* g = arena_array(&a, GlyphPos, r[i].n + 1);
        f32 gx      = x;
        for (int k = 0; k < r[i].n; k++) {
            g[k] = (GlyphPos){r[i].g[k].gid, gx + r[i].g[k].dx, base + r[i].g[k].dy};
            gx += r[i].g[k].adv;
        }
        canvas_draw_glyphs(c, r[i].font, r[i].size, g, r[i].n, &p, r[i].synth_bold,
                           r[i].synth_skew);
        x += r[i].width;
    }
    canvas_restore(c);
    arena_free(&a);
    return MIN(w, box.w);
}

/**
 * Return the x of the caret at byte off; inside a ligature it is interpolated.
 * @param s (Str)
 * @param st (TextStyle)
 * @param off (u32)
 * @return (f32)
 */
f32 ui_text_x(Str s, TextStyle st, u32 off) {
    if (!s.n)
        return 0;
    if (!off || off >= s.n)
        return !off == is_rtl(s) ? ui_text_w(s, st) : 0;
    st           = sized(st);
    Arena a      = {0};
    int n        = 0;
    ShapedRun* r = shape(s, st, &a, &n);
    f32 x = 0, out = -1;
    for (int i = 0; i < n && out < 0; i++) {
        bool rtl = r[i].level & 1;
        for (int k = 0; k < r[i].n;) {
            u32 c0 = r[i].g[k].cluster;
            f32 w  = 0;
            int j  = k;
            while (j < r[i].n && r[i].g[j].cluster == c0)
                w += r[i].g[j++].adv;
            u32 c1 = rtl ? (k ? r[i].g[k - 1].cluster : r[i].end)
                         : (j < r[i].n ? r[i].g[j].cluster : r[i].end);
            if (off >= c0 && off < c1) {
                f32 f = (f32)(off - c0) / (f32)(c1 - c0);
                out   = x + w * (rtl ? 1 - f : f);
                break;
            }
            x += w;
            k = j;
        }
    }
    arena_free(&a);
    return out < 0 ? x : out;
}

/**
 * Return the byte whose caret place is nearest to x.
 * @param s (Str)
 * @param st (TextStyle)
 * @param x (f32)
 * @return (u32)
 */
u32 ui_text_at(Str s, TextStyle st, f32 x) {
    Arena a = {0};
    int n   = 0;
    if (!s.n || x <= 0)
        return s.n && is_rtl(s) ? (u32)s.n : 0;
    ShapedRun* r = shape(s, sized(st), &a, &n);
    f32 at       = 0;
    u32 out      = is_rtl(s) ? 0 : (u32)s.n;
    bool hit     = false;
    for (int i = 0; i < n && !hit; i++) {
        bool rtl = r[i].level & 1;
        for (int k = 0; k < r[i].n;) {
            u32 c0 = r[i].g[k].cluster;
            f32 w  = 0;
            int j  = k;
            while (j < r[i].n && r[i].g[j].cluster == c0)
                w += r[i].g[j++].adv;
            u32 c1 = rtl ? (k ? r[i].g[k - 1].cluster : r[i].end)
                         : (j < r[i].n ? r[i].g[j].cluster : r[i].end);
            if (x < at + w) {
                out = (x < at + w / 2) != rtl ? c0 : c1;
                hit = true;
                break;
            }
            at += w;
            k = j;
        }
    }
    arena_free(&a);
    return MIN(out, (u32)s.n);
}

/**
 * Break a text into lines at spaces, or within a word that is wider than a line.
 * @param s (Str)
 * @param st (TextStyle)
 * @param width (f32)
 * @param max (int) the most lines
 * @param out (Str*) room for max; the last one has all the rest
 * @return (int) number of lines
 */
int ui_wrap(Str s, TextStyle st, f32 width, int max, Str* out) {
    int n = 0;
    for (s = str_trim(str_sub(tr_text(s), 0, 1000)); s.n && n < max; n++) {
        size_t at = s.n;
        if (n < max - 1 && ui_text_w(s, st) > width) {
            f32 begin  = ui_text_x(s, st, 0);
            at         = MAX(1, ui_text_at(s, st, begin > 0 ? begin - width + 7 : width - 7));
            size_t end = at;
            while (end && !ch_ws(s.p[end]))
                end--;
            at = end ? end : at;
        }
        out[n] = str_trim(str_sub(s, 0, at));
        s      = str_trim(str_sub(s, at, s.n));
    }
    return n;
}

/**
 * Append a rounded rectangle, the radius limited to half the shorter side.
 * @param p (Path*)
 * @param r (Rect)
 * @param rad (f32)
 * @return (void)
 */
static void rr(Path* p, Rect r, f32 rad) {
    rad = MIN(rad, MIN(r.w, r.h) / 2);
    path_rrect(p, r, (f32[8]){rad, rad, rad, rad, rad, rad, rad, rad});
}

/**
 * Fill a rounded rectangle.
 * @param c (Canvas*)
 * @param r (Rect)
 * @param rad (f32)
 * @param fill (Color)
 * @return (void)
 */
void ui_rrect(Canvas* c, Rect r, f32 rad, Color fill) {
    Path p = {0};
    rr(&p, r, rad);
    Paint q = paint_color(fill);
    canvas_fill_path(c, &p, false, &q);
    path_free(&p);
}

/**
 * Draw a border px wide inside r.
 * @param c (Canvas*)
 * @param r (Rect)
 * @param rad (f32)
 * @param px (f32)
 * @param col (Color)
 * @return (void)
 */
void ui_border(Canvas* c, Rect r, f32 rad, f32 px, Color col) {
    Path p = {0};
    rr(&p, r, rad);
    rr(&p, (Rect){r.x + px, r.y + px, r.w - 2 * px, r.h - 2 * px}, MAX(0, rad - px));
    Paint q = paint_color(col);
    canvas_fill_path(c, &p, true, &q);
    path_free(&p);
}

/**
 * Draw the shadow of a rounded rectangle around it, moved down by dy.
 * @param c (Canvas*)
 * @param r (Rect)
 * @param rad (f32)
 * @param dy (f32)
 * @param sigma (f32)
 * @param col (Color)
 * @return (void)
 */
void ui_shadow(Canvas* c, Rect r, f32 rad, f32 dy, f32 sigma, Color col) {
    Path hole = {0};
    rr(&hole, r, rad);
    canvas_draw_shadow(c, (Rect){r.x, r.y + dy, r.w, r.h},
                       (f32[8]){rad, rad, rad, rad, rad, rad, rad, rad}, sigma, col, &hole, false);
    path_free(&hole);
}

/**
 * Stroke an arc from angle a0 to a1, in radians, with a line w wide.
 * @param c (Canvas*)
 * @param cx (f32)
 * @param cy (f32)
 * @param r (f32)
 * @param a0 (f32)
 * @param a1 (f32)
 * @param w (f32)
 * @param col (Color)
 * @return (void)
 */
static void arc(Canvas* c, f32 cx, f32 cy, f32 r, f32 a0, f32 a1, f32 w, Color col) {
    Path p = {0};
    path_arc(&p, cx, cy, r, r, 0, a0, a1, false);
    Paint q = paint_color(col);
    canvas_stroke_path(c, &p,
                       &(Stroke){.width = w, .miter = 4, .cap = CAP_ROUND, .join = JOIN_ROUND}, &q);
    path_free(&p);
}

#define TAU 6.2831853f

/**
 * Draw a spinner as it looks at time t_ms, one turn taking 900 ms.
 * @param c (Canvas*)
 * @param cx (f32)
 * @param cy (f32)
 * @param r (f32)
 * @param t (f64)
 * @param track (Color)
 * @param col (Color)
 * @return (void)
 */
void ui_spinner(Canvas* c, f32 cx, f32 cy, f32 r, f64 t, Color track, Color col) {
    f32 a = (f32)fmod(t / 900, 1) * TAU;
    arc(c, cx, cy, r, 0, TAU, 1.7f, track);
    arc(c, cx, cy, r, a, a + TAU * .28f, 1.7f, col);
}

/**
 * Draw a progress ring filled to frac, 0 to 1, from the top.
 * @param c (Canvas*)
 * @param cx (f32)
 * @param cy (f32)
 * @param r (f32)
 * @param frac (f32)
 * @param track (Color)
 * @param col (Color)
 * @return (void)
 */
void ui_ring(Canvas* c, f32 cx, f32 cy, f32 r, f32 frac, Color track, Color col) {
    arc(c, cx, cy, r, 0, TAU, 2, track);
    if (frac > 0)
        arc(c, cx, cy, r, -TAU / 4, -TAU / 4 + TAU * CLAMP(frac, .02f, 1), 2, col);
}
