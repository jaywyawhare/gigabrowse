#include "linux_bus.h"
#include <dlfcn.h>

#define DBUS_NAME(result, name, parameters) "dbus_" #name,

struct BusApi g_dbus;

/**
 * Tell whether libdbus takes a text: it ends programs that send anything but UTF-8.
 * @param text (const char*)
 * @return (bool)
 */
bool bus_clean(const char* text) {
    char back[4];
    const char *p = text, *end = text + strlen(text);
    while (p < end) {
        const char* at = p;
        u32 cp         = utf8_next(&p, end);
        int n          = utf8_put(back, cp);
        if (n != p - at || memcmp(back, at, (size_t)n) != 0 || (cp >= 0xD800 && cp < 0xE000))
            return false;
    }
    return true;
}

/**
 * Append a value.
 * @param it (DBusIter*)
 * @param text (const char*)
 * @return (void)
 */
void bus_put_text(DBusIter* it, const char* text) {
    g_dbus.message_iter_append_basic(it, T_STRING, &text);
}

/**
 * Append a variant holding a simple value.
 * @param it (DBusIter*)
 * @param key (const char*)
 * @param type (int)
 * @param value (const void*)
 * @return (void)
 */
void bus_put_option(DBusIter* it, const char* key, int type, const void* value) {
    DBusIter pair, v;
    const char form[2] = {(char)type, 0};
    g_dbus.message_iter_open_container(it, T_PAIR, NULL, &pair);
    bus_put_text(&pair, key);
    g_dbus.message_iter_open_container(&pair, T_VARIANT, form, &v);
    g_dbus.message_iter_append_basic(&v, type, value);
    g_dbus.message_iter_close_container(&pair, &v);
    g_dbus.message_iter_close_container(it, &pair);
}

/**
 * Read a text and go on to the next value.
 * @param it (DBusIter*)
 * @return (const char*) borrowed from the message; "" when it is something else
 */
const char* bus_get_text(DBusIter* it) {
    const char* s = "";
    int type      = g_dbus.message_iter_get_arg_type(it);
    if (type == T_STRING || type == 'o')
        g_dbus.message_iter_get_basic(it, &s);
    g_dbus.message_iter_next(it);
    return s;
}

/**
 * Go into variants until there is something else.
 * @param it (DBusIter*)
 * @return (int) its type
 */
int bus_unwrap(DBusIter* it) {
    int type = g_dbus.message_iter_get_arg_type(it);
    for (int i = 0; i < 8 && type == T_VARIANT; i++) {
        DBusIter in;
        g_dbus.message_iter_recurse(it, &in);
        *it  = in;
        type = g_dbus.message_iter_get_arg_type(it);
    }
    return type;
}

/**
 * Load libdbus.
 * @return (bool)
 */
bool bus_load(void) {
    static const char* const names[] = {DBUS_FUNCTIONS(DBUS_NAME)};
    void* lib                        = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    void** to                        = (void**)&g_dbus;
    static bool loaded;
    if (loaded)
        return true;
    for (size_t i = 0; lib && i < ARRAY_LEN(names); i++)
        if (!(to[i] = dlsym(lib, names[i])))
            return false;
    return loaded = lib != NULL;
}

/**
 * Read the yes or no of a reply and free it.
 * @param r (DBusMessage*) may be NULL
 * @return (bool)
 */
bool bus_take_bool(DBusMessage* r) {
    DBusIter it;
    u32 yes = 0;
    if (r && g_dbus.message_iter_init(r, &it) && g_dbus.message_iter_get_arg_type(&it) == T_BOOL)
        g_dbus.message_iter_get_basic(&it, &yes);
    if (r)
        g_dbus.message_unref(r);
    return yes != 0;
}
