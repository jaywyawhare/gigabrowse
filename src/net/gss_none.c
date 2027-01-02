#include "gss.h"

/**
 * Give no Kerberos token: this system has no GSS library.
 * @param host (const char*)
 * @param out (Buf*)
 * @return (bool) false
 */
bool gss_token(const char* host, Buf* out) { return false; }
