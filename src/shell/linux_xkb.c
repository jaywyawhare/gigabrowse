#include "linux_app.h"
#include <dlfcn.h>

enum { MODS_DEPRESSED = 1, MODS_EFFECTIVE = 8, KEYMAP_TEXT_V1 = 1 };

enum { COMPOSE_NOTHING, COMPOSE_COMPOSING, COMPOSE_COMPOSED, COMPOSE_CANCELLED };

static struct {
    void *lib, *cx, *map, *state, *plain;
    void *table, *compose;
    void* (*context_new)(int);
    void* (*keymap_new)(void*, const char*, size_t, int, int);
    void (*keymap_unref)(void*);
    void* (*state_new)(void*);
    void (*state_unref)(void*);
    int (*update)(void*, u32, u32, u32, u32, u32, u32);
    int (*mod_active)(void*, const char*, int);
    int (*utf8)(void*, u32, char*, size_t);
    u32 (*sym)(void*, u32);
    int (*repeats)(void*, u32);
    void* (*table_new)(void*, const char*, int);
    void* (*compose_new)(void*, int);
    int (*compose_feed)(void*, u32);
    int (*compose_status)(void*);
    int (*compose_utf8)(void*, char*, size_t);
    void (*compose_reset)(void*);
    int (*mod_index)(void*, const char*);
} xkb;

static u32 us_mods;

/**
 * Load the library, and the table of dead keys for the language of the user.
 * @return (bool) false when it is not there
 */
bool xkb_start(void) {
    const struct {
        void** fn;
        const char* name;
    } fns[] = {{(void**)&xkb.context_new, "xkb_context_new"},
               {(void**)&xkb.keymap_new, "xkb_keymap_new_from_buffer"},
               {(void**)&xkb.keymap_unref, "xkb_keymap_unref"},
               {(void**)&xkb.state_new, "xkb_state_new"},
               {(void**)&xkb.state_unref, "xkb_state_unref"},
               {(void**)&xkb.update, "xkb_state_update_mask"},
               {(void**)&xkb.mod_active, "xkb_state_mod_name_is_active"},
               {(void**)&xkb.utf8, "xkb_state_key_get_utf8"},
               {(void**)&xkb.sym, "xkb_state_key_get_one_sym"},
               {(void**)&xkb.repeats, "xkb_keymap_key_repeats"},
               {(void**)&xkb.table_new, "xkb_compose_table_new_from_locale"},
               {(void**)&xkb.compose_new, "xkb_compose_state_new"},
               {(void**)&xkb.compose_feed, "xkb_compose_state_feed"},
               {(void**)&xkb.compose_status, "xkb_compose_state_get_status"},
               {(void**)&xkb.compose_utf8, "xkb_compose_state_get_utf8"},
               {(void**)&xkb.compose_reset, "xkb_compose_state_reset"},
               {(void**)&xkb.mod_index, "xkb_keymap_mod_get_index"}};

    if (xkb.lib)
        return xkb.cx != NULL;
    xkb.lib = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!xkb.lib)
        return false;
    for (size_t i = 0; i < ARRAY_LEN(fns); i++)
        if (!(*fns[i].fn = dlsym(xkb.lib, fns[i].name)))
            return false;
    xkb.cx           = xkb.context_new(0);
    const char* lang = getenv("LC_ALL");
    lang             = lang && *lang ? lang : getenv("LC_CTYPE");
    lang             = lang && *lang ? lang : getenv("LANG");
    xkb.table        = xkb.cx ? xkb.table_new(xkb.cx, lang && *lang ? lang : "C", 0) : NULL;
    xkb.compose      = xkb.table ? xkb.compose_new(xkb.table, 0) : NULL;
    return xkb.cx != NULL;
}

/**
 * Take over the keymap of the server.
 * @param text (const char*)
 * @param n (size_t)
 * @return (bool)
 */
bool xkb_keymap(const char* text, size_t n) {
    void* map = xkb.cx ? xkb.keymap_new(xkb.cx, text, strnlen(text, n), KEYMAP_TEXT_V1, 0) : NULL;
    if (!map)
        return false;
    if (xkb.map) {
        xkb.state_unref(xkb.state);
        xkb.state_unref(xkb.plain);
        xkb.keymap_unref(xkb.map);
    }
    xkb.map   = map;
    xkb.state = xkb.state_new(map);
    xkb.plain = xkb.state_new(map);
    return true;
}

/**
 * Return the bit of a modifier in the masks of the server.
 * @param name (const char*)
 * @return (u32)
 */
static u32 bit_of(const char* name) {
    int i = xkb.mod_index(xkb.map, name);
    return i >= 0 && i < 32 ? 1u << i : 0;
}

/**
 * Follow the modifier keys as the server tells them.
 * @param depressed (u32)
 * @param latched (u32)
 * @param locked (u32)
 * @param group (u32) the layout
 * @return (void)
 */
void xkb_mods(u32 depressed, u32 latched, u32 locked, u32 group) {
    us_mods = depressed | latched;
    if (!xkb.map)
        return;
    u32 keep = ~(bit_of("Control") | bit_of("Mod1") | bit_of("Mod4"));
    xkb.update(xkb.state, depressed, latched, locked, 0, 0, group);
    xkb.update(xkb.plain, depressed & keep, latched & keep, locked, 0, 0, group);
}

/**
 * Return the modifier keys that are held.
 * @return (Mods)
 */
Mods xkb_held(void) {
    if (!xkb.map)
        return (Mods){
            .shift = us_mods & 1, .ctrl = us_mods & 4, .alt = us_mods & 8, .meta = us_mods & 64};
    return (Mods){.shift = xkb.mod_active(xkb.state, "Shift", MODS_EFFECTIVE) > 0,
                  .ctrl  = xkb.mod_active(xkb.state, "Control", MODS_EFFECTIVE) > 0,
                  .alt   = xkb.mod_active(xkb.state, "Mod1", MODS_EFFECTIVE) > 0,
                  .meta  = xkb.mod_active(xkb.state, "Mod4", MODS_EFFECTIVE) > 0};
}

/**
 * Append what a key types on a US keyboard.
 * @param evdev (int)
 * @param out (char[16])
 * @return (void)
 */
static void us_type(int evdev, char out[16]) {
    static const char low[] =
        "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
    static const char up[] =
        "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
    out[0] = evdev > 0 && evdev < (int)sizeof low - 1 ? (us_mods & 1 ? up : low)[evdev] : 0;
    out[1] = 0;
}

/**
 * Tell what a key types now, with dead keys and Compose taken into account.
 * @param evdev (int)
 * @param compose (bool) it was pressed, and its text is for a field
 * @param text (Buf*) gets the text, NUL-terminated
 * @param plain (char[16]) gets what it types without Control, Alt and Super
 * @return (void)
 */
void xkb_type(int evdev, bool compose, Buf* text, char plain[16]) {
    char out[64] = "";
    if (!xkb.map) {
        us_type(evdev, plain);
        buf_puts(text, str_c(plain));
        buf_putc(text, 0);
        return;
    }
    u32 key = (u32)evdev + 8;
    xkb.utf8(xkb.plain, key, plain, 16);
    xkb.utf8(xkb.state, key, out, sizeof out);
    if (compose && xkb.compose) {
        xkb.compose_feed(xkb.compose, xkb.sym(xkb.state, key));
        int status = xkb.compose_status(xkb.compose);
        if (status == COMPOSE_COMPOSED)
            xkb.compose_utf8(xkb.compose, out, sizeof out);
        else if (status != COMPOSE_NOTHING)
            out[0] = 0;
        if (status == COMPOSE_COMPOSED || status == COMPOSE_CANCELLED)
            xkb.compose_reset(xkb.compose);
    }
    buf_puts(text, str_c(out));
    buf_putc(text, 0);
}

/**
 * Tell whether a key is AltGr in the layout that is in use.
 * @param evdev (int)
 * @return (bool)
 */
bool xkb_level3(int evdev) { return xkb.map && xkb.sym(xkb.state, (u32)evdev + 8) == KEY_LEVEL3; }

/**
 * Tell whether a key repeats while it is held.
 * @param evdev (int)
 * @return (bool)
 */
bool xkb_repeats(int evdev) {
    return xkb.map ? xkb.repeats(xkb.map, (u32)evdev + 8) > 0
                   : evdev != 42 && evdev != 54 && evdev != 29 && evdev != 97 && evdev != 56 &&
                         evdev != 100 && evdev != 125 && evdev != 126 && evdev != 58;
}
