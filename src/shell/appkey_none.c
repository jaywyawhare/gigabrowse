#include "vault.h"

/**
 * Tell that programs cannot share secrets here.
 * @return (bool)
 */
bool secret_shares(void) { return false; }

/**
 * Tell how a key would be made out of a password, which there is none of here.
 * @return (int) 0
 */
int secret_cookie_rounds(void) { return 0; }

/**
 * Say that there is no way to a secret of another program.
 * @param service (const char*)
 * @param account (const char*)
 * @param out (Buf*)
 * @return (SecretState)
 */
SecretState secret_of_app(const char* service, const char* account, Buf* out) {
    return SECRET_NO_STORE;
}
