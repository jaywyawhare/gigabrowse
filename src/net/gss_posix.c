#include "gss.h"
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#if defined(__APPLE__) && defined(__x86_64__)
#pragma pack(push, 2)
#endif
typedef struct {
    u32 length;
    void* elements;
} GssOid;

typedef struct {
    size_t length;
    void* value;
} GssBuffer;
#if defined(__APPLE__) && defined(__x86_64__)
#pragma pack(pop)
#endif

typedef struct {
    u32 (*import_name)(u32*, GssBuffer*, GssOid*, void**);
    u32 (*init)(u32*, void*, void**, void*, GssOid*, u32, u32, void*, GssBuffer*, GssOid**,
                GssBuffer*, u32*, u32*);
    u32 (*release_buffer)(u32*, GssBuffer*);
    u32 (*release_name)(u32*, void**);
    u32 (*delete_context)(u32*, void**, GssBuffer*);
} Gss;

static Gss g_gss;
static bool g_there;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;

/**
 * Load the system's GSS library, if it has one.
 * @return (void)
 */
static void load(void) {
    static const char* const libs[]  = {"/System/Library/Frameworks/GSS.framework/GSS",
                                        "libgssapi_krb5.so.2", "libgssapi.so.3"};
    static const char* const names[] = {"gss_import_name", "gss_init_sec_context",
                                        "gss_release_buffer", "gss_release_name",
                                        "gss_delete_sec_context"};
    void* lib                        = NULL;
    for (size_t i = 0; !lib && i < ARRAY_LEN(libs); i++)
        lib = dlopen(libs[i], RTLD_NOW | RTLD_LOCAL);
    void** to = (void**)&g_gss;
    g_there   = lib != NULL;
    for (size_t i = 0; g_there && i < ARRAY_LEN(names); i++)
        g_there = (to[i] = dlsym(lib, names[i])) != NULL;
}

/**
 * Make the token that says to a server who we are by our Kerberos ticket (RFC 4559).
 * @param host (const char*) of the server, which is asked for as HTTP@host
 * @param out (Buf*)
 * @return (bool) false: there is no library or no ticket for that server
 */
bool gss_token(const char* host, Buf* out) {
    static GssOid hostbased = {10, (void*)"\x2a\x86\x48\x86\xf7\x12\x01\x02\x01\x04"};
    static GssOid spnego    = {6, (void*)"\x2b\x06\x01\x05\x05\x02"};
    pthread_once(&g_once, load);
    if (!g_there)
        return false;
    char service[300];
    u32 minor = 0, released = 0;
    void *name = NULL, *context = NULL;
    snprintf(service, sizeof service, "HTTP@%s", host);
    GssBuffer text = {strlen(service), service}, token = {0};
    if (g_gss.import_name(&minor, &text, &hostbased, &name))
        return false;
    const u32 major = g_gss.init(&minor, NULL, &context, name, &spnego, 0, 0, NULL, NULL, NULL,
                                 &token, NULL, NULL);
    const bool ok   = !(major >> 16) && token.length;
    if (ok)
        buf_put(out, token.value, token.length);
    if (token.value)
        g_gss.release_buffer(&released, &token);
    if (context)
        g_gss.delete_context(&released, &context, NULL);
    g_gss.release_name(&released, &name);
    return ok;
}
