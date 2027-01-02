#include "vault.h"
#include "os.h"
#include <stdio.h>

SecretStandIn secret_stand_in = {.owner = true};

static const char* const starts[SECRET__N] = {
    [SECRET_LOGINS] = "",    [SECRET_CARDS] = "cards ", [SECRET_PASSKEYS] = "passkeys:",
    [SECRET_SYNC] = "sync:", [SECRET_LOCKS] = "locks:", [SECRET_PHONES] = "phones:"};

/**
 * Tell what a secret of a name holds.
 * @param name (const char*)
 * @param folder (const char**) gets the folder of the profile that it is for; may be NULL
 * @return (SecretKind)
 */
SecretKind secret_kind(const char* name, const char** folder) {
    SecretKind kind = SECRET_LOGINS;
    for (int i = SECRET_CARDS; i < SECRET__N; i++)
        if (str_starts(str_c(name), str_c(starts[i])))
            kind = (SecretKind)i;
    if (folder)
        *folder = name + strlen(starts[kind]);
    return kind;
}

/**
 * Make the name of a secret.
 * @param kind (SecretKind)
 * @param folder (const char*) of the profile; NULL: it is in memory
 * @param out (char*)
 * @param cap (size_t)
 * @return (const char*) out
 */
const char* secret_named(SecretKind kind, const char* folder, char* out, size_t cap) {
    snprintf(out, cap, "%s%s", starts[kind], folder ? folder : "in memory");
    return out;
}

/**
 * Return what stands in for a secret while the store of the system is not to be used.
 * @param name (const char*)
 * @return (Buf*)
 */
Buf* secret_stand_for(const char* name) {
    Buf* const all[SECRET__N] = {
        [SECRET_LOGINS] = &secret_stand_in.data,   [SECRET_CARDS] = &secret_stand_in.cards,
        [SECRET_PASSKEYS] = &secret_stand_in.keys, [SECRET_SYNC] = &secret_stand_in.sync,
        [SECRET_LOCKS] = &secret_stand_in.locks,   [SECRET_PHONES] = &secret_stand_in.phones};
    return all[secret_kind(name, NULL)];
}

/**
 * Read a secret from what stands in for the store.
 * @param name (const char*)
 * @param out (Buf*) empty
 * @return (SecretState)
 */
SecretState secret_stand_read(const char* name, Buf* out) {
    if (secret_stand_in.state != SECRET_OK)
        return secret_stand_in.state;
    buf_puts(out, buf_str(secret_stand_for(name)));
    return out->n ? SECRET_OK : SECRET_NONE;
}

/**
 * Store a secret in what stands in for the store.
 * @param name (const char*)
 * @param data (Str)
 * @return (SecretState)
 */
SecretState secret_stand_write(const char* name, Str data) {
    if (secret_stand_in.state == SECRET_OK) {
        secret_free(secret_stand_for(name));
        buf_puts(secret_stand_for(name), data);
    }
    return secret_stand_in.state;
}

/**
 * Give the secret of another program from what stands in for the store.
 * @param service (const char*) that was asked for
 * @param out (Buf*) empty
 * @return (SecretState)
 */
SecretState secret_stand_app(const char* service, Buf* out) {
    secret_stand_in.asked++;
    snprintf(secret_stand_in.why, sizeof secret_stand_in.why, "%s", service);
    if (secret_stand_in.state != SECRET_OK)
        return secret_stand_in.state;
    buf_puts(out, buf_str(&secret_stand_in.others));
    return out->n ? SECRET_OK : SECRET_NONE;
}

/**
 * Note that the owner was asked, and answer for them.
 * @param why (const char*)
 * @return (bool)
 */
bool secret_stand_ask(const char* why) {
    secret_stand_in.asked++;
    snprintf(secret_stand_in.why, sizeof secret_stand_in.why, "%s", why);
    return secret_stand_in.owner;
}

#define SEALED S("sealed 1\n")

SecretSeal* secret_seal;

/**
 * Make the path of the file for a secret.
 * @param name (const char*)
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool) false when there is no room for it
 */
static bool file_of(const char* name, char* out, size_t cap) {
    const char* folder;
    const int kind = (int)secret_kind(name, &folder);
    const int n    = snprintf(out, cap, "%s/secret-%d", folder, kind);
    return *folder && n > 0 && (size_t)n < cap;
}

/**
 * Read a secret out of its file.
 * @param name (const char*)
 * @param out (Buf*) empty; free it with secret_free
 * @return (SecretState)
 */
SecretState secret_file_read(const char* name, Buf* out) {
    char path[4096];
    if (!file_of(name, path, sizeof path))
        return SECRET_FAILED;
    if (!os_exists(path))
        return SECRET_NONE;
    Buf raw = {0};
    bool ok = file_read(path, &raw) && raw.n;
    if (ok && str_starts(buf_str(&raw), SEALED)) {
        const Str in = {raw.p + SEALED.n, raw.n - SEALED.n};
        ok           = secret_seal && secret_seal(true, in, out) && out->n;
    } else if (ok) {
        buf_reserve(out, raw.n + 1);
        buf_puts(out, buf_str(&raw));
        if (secret_seal && secret_file_write(name, buf_str(out)) != SECRET_OK)
            LOGW("secrets", "a plain file could not be sealed");
    }
    secret_free(&raw);
    return ok ? SECRET_OK : SECRET_FAILED;
}

/**
 * Write a secret into its file.
 * @param name (const char*)
 * @param data (Str) empty: there is to be none
 * @return (SecretState)
 */
SecretState secret_file_write(const char* name, Str data) {
    char path[4096];
    if (!file_of(name, path, sizeof path))
        return SECRET_FAILED;
    if (!data.n)
        return !os_exists(path) || os_remove(path) ? SECRET_OK : SECRET_FAILED;
    Buf sealed = {0};
    bool ok    = true;
    if (secret_seal) {
        buf_puts(&sealed, SEALED);
        ok = secret_seal(false, data, &sealed);
    }
    ok = ok && file_replace(path, secret_seal ? buf_str(&sealed) : data, true);
    buf_free(&sealed);
    return ok ? SECRET_OK : SECRET_FAILED;
}
