#include "media_nal.h"
#include <dlfcn.h>

/**
 * Load functions out of a library of the system.
 * @param name (const char*)
 * @param to (void**)
 * @param names (const char* const*)
 * @return (void*) the library, or NULL
 */
void* media_dlopen(const char* name, void** to, const char* const* names) {
    void* lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        return NULL;
    for (size_t i = 0; names[i]; i++)
        if (!(to[i] = dlsym(lib, names[i]))) {
            dlclose(lib);
            return NULL;
        }
    return lib;
}
