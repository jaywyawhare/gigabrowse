#include "appinfo.h"
#include "os.h"
#include <string.h>

/**
 * Load the AppArmor profile of the Debian package, which dpkg runs this for after unpacking.
 * @param argc (int)
 * @param argv (char**) "configure" when the package is being set up
 * @return (int) always 0: a system that refuses the profile still gets the browser
 */
int main(int argc, char** argv) {
    static const char* const load[] = {"/usr/sbin/apparmor_parser",    "-r", "-T", "-W",
                                       "/etc/apparmor.d/" APP_PROGRAM, NULL};
    OsChild child;
    int code;
    if (argc > 1 && !strcmp(argv[1], "configure") && os_exists("/sys/kernel/security/apparmor") &&
        os_exists(load[0]) && os_spawn(load, false, &child))
        os_child_done(&child, 60000, &code);
    return 0;
}
