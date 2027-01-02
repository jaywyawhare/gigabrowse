#include "linux_app.h"
#include "vault.h"

/**
 * Tell that programs can share secrets here: the keyring of a desktop gives them to who the user
 * has let in.
 * @return (bool)
 */
bool secret_shares(void) {
#ifdef __ANDROID__
    return false;
#else
    return true;
#endif
}

/**
 * Tell how the key for the cookies of another browser is made out of its password.
 * @return (int) the rounds of PBKDF2
 */
int secret_cookie_rounds(void) { return 1; }

/**
 * Read the key under which a browser made from Chromium keeps its cookies.
 * @param service (const char*) what it is called for the user
 * @param account (const char*) the name under which that browser keeps it in the keyring
 * @param out (Buf*) empty; free it with secret_free
 * @return (SecretState)
 */
SecretState secret_of_app(const char* service, const char* account, Buf* out) {
    return secrets_live() ? secret_keyring_of(account, out) : secret_stand_app(service, out);
}
