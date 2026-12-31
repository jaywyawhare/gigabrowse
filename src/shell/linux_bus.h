#ifndef LINUX_BUS_H
#define LINUX_BUS_H
#include "base.h"

typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage DBusMessage;

typedef struct DBusError {
    const char *name, *message;
    unsigned bits;
    void* pad;
} DBusError;

typedef struct DBusIter {
    void* room[16];
} DBusIter;

enum {
    T_ARRAY   = 'a',
    T_VARIANT = 'v',
    T_STRING  = 's',
    T_BOOL    = 'b',
    T_U32     = 'u',
    T_BYTE    = 'y',
    T_PATH    = 'o',
    T_STRUCT  = 'r',
    T_PAIR    = 'e',
    T_DOUBLE  = 'd',
    T_CALL    = 1,
    T_REPLY   = 2,
    T_ERROR   = 3
};

#define DBUS_FUNCTIONS(F)                                                                          \
    F(DBusConnection*, connection_open_private, (const char*, DBusError*))                         \
    F(u32, bus_register, (DBusConnection*, DBusError*))                                            \
    F(int, bus_request_name, (DBusConnection*, const char*, u32, DBusError*))                      \
    F(const char*, bus_get_unique_name, (DBusConnection*))                                         \
    F(DBusMessage*, message_new_method_return, (DBusMessage*))                                     \
    F(DBusMessage*, message_new_error, (DBusMessage*, const char*, const char*))                   \
    F(DBusMessage*, message_new_signal, (const char*, const char*, const char*))                   \
    F(void, message_set_auto_start, (DBusMessage*, u32))                                           \
    F(const char*, message_get_member, (DBusMessage*))                                             \
    F(const char*, message_get_interface, (DBusMessage*))                                          \
    F(u32, message_get_no_reply, (DBusMessage*))                                                   \
    F(void, error_init, (DBusError*))                                                              \
    F(void, error_free, (DBusError*))                                                              \
    F(DBusConnection*, bus_get_private, (int, DBusError*))                                         \
    F(void, bus_add_match, (DBusConnection*, const char*, DBusError*))                             \
    F(void, connection_set_exit_on_disconnect, (DBusConnection*, u32))                             \
    F(u32, connection_get_unix_fd, (DBusConnection*, int*))                                        \
    F(u32, connection_read_write, (DBusConnection*, int))                                          \
    F(DBusMessage*, connection_pop_message, (DBusConnection*))                                     \
    F(u32, connection_send, (DBusConnection*, DBusMessage*, u32*))                                 \
    F(DBusMessage*, connection_send_with_reply_and_block,                                          \
      (DBusConnection*, DBusMessage*, int, DBusError*))                                            \
    F(void, connection_flush, (DBusConnection*))                                                   \
    F(void, connection_close, (DBusConnection*))                                                   \
    F(void, connection_unref, (DBusConnection*))                                                   \
    F(DBusMessage*, message_new_method_call, (const char*, const char*, const char*, const char*)) \
    F(void, message_unref, (DBusMessage*))                                                         \
    F(DBusMessage*, message_ref, (DBusMessage*))                                                   \
    F(int, message_iter_get_element_type, (DBusIter*))                                             \
    F(void, message_iter_get_fixed_array, (DBusIter*, void*, int*))                                \
    F(u32, message_iter_append_fixed_array, (DBusIter*, int, const void*, int))                    \
    F(int, message_get_type, (DBusMessage*))                                                       \
    F(u32, message_get_reply_serial, (DBusMessage*))                                               \
    F(u32, message_is_signal, (DBusMessage*, const char*, const char*))                            \
    F(const char*, message_get_path, (DBusMessage*))                                               \
    F(u32, message_iter_init, (DBusMessage*, DBusIter*))                                           \
    F(int, message_iter_get_arg_type, (DBusIter*))                                                 \
    F(void, message_iter_get_basic, (DBusIter*, void*))                                            \
    F(void, message_iter_recurse, (DBusIter*, DBusIter*))                                          \
    F(u32, message_iter_next, (DBusIter*))                                                         \
    F(void, message_iter_init_append, (DBusMessage*, DBusIter*))                                   \
    F(u32, message_iter_append_basic, (DBusIter*, int, const void*))                               \
    F(u32, message_iter_open_container, (DBusIter*, int, const char*, DBusIter*))                  \
    F(u32, message_iter_close_container, (DBusIter*, DBusIter*))

#define DBUS_MEMBER(result, name, parameters) result(*name) parameters;

extern struct BusApi {
    DBUS_FUNCTIONS(DBUS_MEMBER)
} g_dbus;

bool bus_load(void);
bool bus_clean(const char* text);
void bus_put_text(DBusIter* it, const char* text);
void bus_put_option(DBusIter* it, const char* key, int type, const void* value);
const char* bus_get_text(DBusIter* it);
int bus_unwrap(DBusIter* it);
bool bus_take_bool(DBusMessage* r);
#endif
