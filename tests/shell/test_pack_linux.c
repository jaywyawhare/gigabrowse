#include "appinfo.h"
#include "image.h"
#include "../scratch.h"
#include "../test.h"
#include <unistd.h>

/**
 * Tell whether a text contains another.
 * @param h (Str)
 * @param n (const char*)
 * @return (bool)
 */
static bool has(Str h, const char* n) { return str_find(h, str_c(n)) >= 0; }

/**
 * Write a dummy Linux program that pack_linux will take.
 * @param path (const char*)
 * @param machine (u8) 62 for x86_64, 183 for arm64
 * @return (bool)
 */
static bool fake_elf(const char* path, u8 machine) {
    u8 elf[64] = {0x7f, 'E', 'L', 'F', 2, 1};
    elf[18]    = machine;
    return file_write(path, str_n((char*)elf, sizeof elf));
}

/**
 * Return the pack_linux beside this test's output tree.
 * @param self (const char*) argv[0]
 * @param out (char*)
 * @param cap (size_t)
 * @return (bool)
 */
static bool pack_path(const char* self, char* out, size_t cap) {
    char dir[600];
    char* slash;
    snprintf(dir, sizeof dir, "%s", self);
    for (int i = 0; i < 3; i++) {
        slash = strrchr(dir, '/');
        if (!slash)
            return false;
        *slash = 0;
    }
    if (snprintf(out, cap, "%s/pack_linux", dir) >= (int)cap)
        return false;
    return access(out, X_OK) == 0;
}

/**
 * Find a member of an ar archive.
 * @param ar (Str)
 * @param name (const char*)
 * @param out (Str*)
 * @return (bool)
 */
static bool ar_member(Str ar, const char* name, Str* out) {
    size_t at = 8, nlen = strlen(name);
    if (ar.n < 8 || memcmp(ar.p, "!<arch>\n", 8))
        return false;
    while (at + 60 <= ar.n) {
        unsigned long size = strtoul(ar.p + at + 48, NULL, 10);
        if (at + 60 + size > ar.n)
            return false;
        if (!strncmp(ar.p + at, name, nlen) && (ar.p[at + nlen] == ' ' || ar.p[at + nlen] == '/')) {
            *out = str_n(ar.p + at + 60, size);
            return true;
        }
        at += 60 + size + (size & 1);
    }
    return false;
}

/**
 * Find a file in a ustar archive.
 * @param tar (Str)
 * @param name (const char*)
 * @param out (Str*)
 * @return (bool)
 */
static bool tar_file(Str tar, const char* name, Str* out) {
    size_t at = 0;
    while (at + 512 <= tar.n) {
        unsigned long size = strtoul(tar.p + at + 124, NULL, 8);
        size_t n           = strnlen(tar.p + at, 100);
        if (!n)
            return false;
        if (at + 512 + size > tar.n)
            return false;
        if ((n == strlen(name) && !memcmp(tar.p + at, name, n)) ||
            (n == strlen(name) + 2 && tar.p[at] == '.' && tar.p[at + 1] == '/' &&
             !memcmp(tar.p + at + 2, name, strlen(name)))) {
            *out = str_n(tar.p + at + 512, size);
            return true;
        }
        at += 512 + (size + 511) / 512 * 512;
    }
    return false;
}

/**
 * Read a named file out of a member of a Debian package.
 * @param path (const char*)
 * @param member (const char*)
 * @param name (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool deb_file(const char* path, const char* member, const char* name, Buf* out) {
    Buf deb = {0}, tar = {0};
    Str data, plain;
    bool ok = file_read(path, &deb) && ar_member(buf_str(&deb), member, &data) &&
              inflate_gzip(data, &tar, 64u << 20) && tar_file(buf_str(&tar), name, &plain);
    if (ok) {
        buf_puts(out, plain);
        buf_putc(out, 0);
    }
    buf_free(&deb);
    buf_free(&tar);
    return ok;
}

/**
 * Read a named file out of a gzip ustar archive.
 * @param path (const char*)
 * @param name (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool tgz_file(const char* path, const char* name, Buf* out) {
    Buf packed = {0}, tar = {0};
    Str plain;
    bool ok = file_read(path, &packed) && inflate_gzip(buf_str(&packed), &tar, 64u << 20) &&
              tar_file(buf_str(&tar), name, &plain);
    if (ok) {
        buf_puts(out, plain);
        buf_putc(out, 0);
    }
    buf_free(&packed);
    buf_free(&tar);
    return ok;
}

/**
 * Read a file from disk into a buffer with a trailing zero.
 * @param path (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool disk_file(const char* path, Buf* out) {
    if (!file_read(path, out))
        return false;
    buf_putc(out, 0);
    return true;
}

/**
 * Check what the two profiles may do: the browser's, and that of its children.
 * @param profile (Str)
 * @return (void)
 */
static void check_narrow(Str profile) {
    const ptrdiff_t at = str_find(profile, S("profile " APP_PROGRAM "-child "));
    CHECK(at > 0);
    if (at <= 0)
        return;
    const Str main_one = str_sub(profile, 0, (size_t)at);
    const Str child    = str_sub(profile, (size_t)at, profile.n);
    CHECK(has(main_one, "mediate_deleted") && has(child, "mediate_deleted"));
    CHECK(has(main_one, "capability sys_admin,"));
    CHECK(!has(main_one, "@{HOME}/** P") && !has(main_one, "mount,"));
    CHECK(!has(main_one, "  ptrace,") && !has(child, "ptrace"));
    CHECK(has(main_one, "deny @{HOME}/{bin,.local/bin}/"));
    CHECK(has(main_one, "deny @{HOME}/.config/{autostart,"));
    CHECK(has(main_one, "deny @{HOME}/.{*rc,bash*,profile,"));
    CHECK(has(main_one, "deny @{HOME}/.ssh/id_"));
    CHECK(has(main_one, "/usr/share/poppler"));
    static const char* const gone[] = {"sys_chroot", "setuid",   "setgid",    "sys_nice",
                                       "net_bind",   "  mount,", "umount,\n", "/tmp/"};
    for (size_t i = 0; i < ARRAY_LEN(gone); i++)
        CHECK(!has(child, gone[i]));
    CHECK(has(child, "/etc/glvnd"));
    CHECK(has(child, "/usr/{,local/}share/fonts/{,**} r,"));
    CHECK(has(main_one, "/proc/pressure/memory rw,"));
}

/**
 * Check the AppArmor profile that a package carries.
 * @param profile (Str)
 * @return (void)
 */
static void check_profile(Str profile) {
    CHECK(has(profile, "browser-child"));
    CHECK(has(profile, "browser-child-jit"));
    CHECK(has(profile, "browser-child-gpu"));
    CHECK(has(profile, "browser-child-net"));
    CHECK(has(profile, "/usr{,/local}/lib/" APP_PROGRAM "/browser-child{,-jit,-gpu,-net}"));
    CHECK(has(profile, "userns"));
    CHECK(has(profile, "abi <abi/4.0>"));
    CHECK(!has(profile, "flags=(unconfined)"));
    CHECK(has(profile, "dbus"));
    CHECK(has(profile, "/dev/snd"));
    CHECK(has(profile, "/dev/video"));
    CHECK(has(profile, "/dev/dri"));
    CHECK(has(profile, "pulse"));
    CHECK(has(profile, "/usr/share/hunspell"));
    CHECK(has(profile, "/usr/share/myspell"));
    CHECK(has(profile, "/usr/share/enchant"));
    CHECK(has(profile, "/usr/share/cups"));
    CHECK(has(profile, "/etc/cups"));
    CHECK(has(profile, "/run/cups"));
    CHECK(has(profile, "/var/run/cups"));
    check_narrow(profile);
}

/**
 * Check the polkit action that a package carries.
 * @param policy (Str)
 * @return (void)
 */
static void check_policy(Str policy) {
    CHECK(has(policy, APP_ID ".owner"));
    CHECK(has(policy, "auth_self"));
    CHECK(has(policy, "<policyconfig>"));
}

/**
 * Check the Debian package for the profile and the polkit action.
 * @param outdir (const char*)
 * @return (void)
 */
static void check_deb(const char* outdir) {
    char deb[600];
    Buf profile = {0}, policy = {0}, beside = {0};
    snprintf(deb, sizeof deb, "%s/" APP_PROGRAM "_" APP_VERSION "_amd64.deb", outdir);
    if (!os_exists(deb))
        snprintf(deb, sizeof deb, "%s/" APP_PROGRAM "_" APP_VERSION "_arm64.deb", outdir);
    Buf hook = {0};
    CHECK(deb_file(deb, "control.tar.gz", "postinst", &hook));
    CHECK(hook.n > 4 && !memcmp(hook.p, "\177ELF", 4));
    buf_free(&hook);
    CHECK(deb_file(deb, "data.tar.gz", "etc/apparmor.d/" APP_PROGRAM, &profile));
    check_profile(buf_str(&profile));
    CHECK(deb_file(deb, "data.tar.gz", "usr/share/polkit-1/actions/" APP_ID ".policy", &policy));
    check_policy(buf_str(&policy));
    CHECK(deb_file(deb, "data.tar.gz", "usr/lib/" APP_PROGRAM "/apparmor", &beside));
    CHECK(has(buf_str(&beside), "/usr/share/hunspell"));
    buf_free(&beside);
    CHECK(deb_file(deb, "data.tar.gz", "usr/lib/" APP_PROGRAM "/" APP_ID ".policy", &beside));
    check_policy(buf_str(&beside));
    buf_free(&profile);
    buf_free(&policy);
    buf_free(&beside);
}

/**
 * Check the tar archive for the profile and the polkit action.
 * @param outdir (const char*)
 * @param arch (const char*)
 * @return (void)
 */
static void check_tar(const char* outdir, const char* arch) {
    char tgz[600];
    Buf profile = {0}, policy = {0}, beside = {0};
    snprintf(tgz, sizeof tgz, "%s/" APP_PROGRAM "-" APP_VERSION "-linux-%s.tar.gz", outdir, arch);
    CHECK(tgz_file(tgz, APP_PROGRAM "-" APP_VERSION "/etc/apparmor.d/" APP_PROGRAM, &profile));
    check_profile(buf_str(&profile));
    CHECK(tgz_file(tgz, APP_PROGRAM "-" APP_VERSION "/share/polkit-1/actions/" APP_ID ".policy",
                   &policy));
    check_policy(buf_str(&policy));
    CHECK(tgz_file(tgz, APP_PROGRAM "-" APP_VERSION "/lib/" APP_PROGRAM "/apparmor", &beside));
    CHECK(has(buf_str(&beside), "/run/cups"));
    buf_free(&beside);
    CHECK(tgz_file(tgz, APP_PROGRAM "-" APP_VERSION "/lib/" APP_PROGRAM "/" APP_ID ".policy",
                   &beside));
    check_policy(buf_str(&beside));
    buf_free(&profile);
    buf_free(&policy);
    buf_free(&beside);
}

/**
 * Check the AppDir for the profile and the polkit action.
 * @param outdir (const char*)
 * @return (void)
 */
static void check_appdir(const char* outdir) {
    char path[800];
    Buf profile = {0}, policy = {0}, beside = {0};
    snprintf(path, sizeof path, "%s/" APP_NAME ".AppDir/etc/apparmor.d/" APP_PROGRAM, outdir);
    CHECK(disk_file(path, &profile));
    check_profile(buf_str(&profile));
    snprintf(path, sizeof path,
             "%s/" APP_NAME ".AppDir/usr/share/polkit-1/actions/" APP_ID ".policy", outdir);
    CHECK(disk_file(path, &policy));
    check_policy(buf_str(&policy));
    snprintf(path, sizeof path, "%s/" APP_NAME ".AppDir/usr/lib/" APP_PROGRAM "/apparmor", outdir);
    CHECK(disk_file(path, &beside));
    CHECK(has(buf_str(&beside), "/etc/cups"));
    buf_free(&beside);
    snprintf(path, sizeof path, "%s/" APP_NAME ".AppDir/usr/lib/" APP_PROGRAM "/" APP_ID ".policy",
             outdir);
    CHECK(disk_file(path, &beside));
    check_policy(buf_str(&beside));
    buf_free(&profile);
    buf_free(&policy);
    buf_free(&beside);
}

/**
 * Pack dummy programs and check what each Linux package carries.
 * @param pack (const char*)
 * @param dir (const char*)
 * @return (void)
 */
static void test_packages(const char* pack, const char* dir) {
    char bin[600], child[600], jit[600], gpu[600], net[600], hook[600], outdir[600];
    u8 machine       = 62;
    const char* arch = "x86_64";
    OsChild proc;
    int code = -1;
#if defined(__aarch64__)
    machine = 183;
    arch    = "aarch64";
#endif
    snprintf(bin, sizeof bin, "%s/browser", dir);
    snprintf(child, sizeof child, "%s/browser-child", dir);
    snprintf(jit, sizeof jit, "%s/browser-child-jit", dir);
    snprintf(gpu, sizeof gpu, "%s/browser-child-gpu", dir);
    snprintf(net, sizeof net, "%s/browser-child-net", dir);
    snprintf(hook, sizeof hook, "%s/postinst", dir);
    snprintf(outdir, sizeof outdir, "%s/out", dir);
    CHECK(fake_elf(bin, machine) && fake_elf(child, machine) && fake_elf(jit, machine) &&
          fake_elf(gpu, machine) && fake_elf(net, machine) && fake_elf(hook, machine));
    const bool spawned = os_spawn(
        (const char*[]){pack, bin, child, jit, gpu, net, hook, outdir, NULL}, false, &proc);
    CHECK(spawned);
    CHECK(spawned && os_child_done(&proc, 20000, &code) && code == 0);
    check_deb(outdir);
    check_tar(outdir, arch);
    check_appdir(outdir);
}

/**
 * Run all tests.
 * @param argc (int)
 * @param argv (char**)
 * @return (int) the exit status
 */
int main(int argc, char** argv) {
    ScratchPath dir;
    char pack[600] = {0};
    UNUSED(argc);
    CHECK(scratch_new(dir, "packlinux"));
    CHECK(pack_path(argv[0], pack, sizeof pack));
    if (pack[0] && dir[0])
        test_packages(pack, dir);
    CHECK(scratch_free(dir));
    TEST_DONE();
}
