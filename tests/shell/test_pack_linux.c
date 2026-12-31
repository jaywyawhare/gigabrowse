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
 * Read the AppArmor profile out of a Debian package.
 * @param path (const char*)
 * @param out (Buf*)
 * @return (bool)
 */
static bool deb_profile(const char* path, Buf* out) {
    Buf deb = {0}, tar = {0};
    Str data, plain;
    bool ok = file_read(path, &deb) && ar_member(buf_str(&deb), "data.tar.gz", &data) &&
              inflate_gzip(data, &tar, 64u << 20) &&
              tar_file(buf_str(&tar), "etc/apparmor.d/" APP_PROGRAM, &plain);
    if (ok) {
        buf_puts(out, plain);
        buf_putc(out, 0);
    }
    buf_free(&deb);
    buf_free(&tar);
    return ok;
}

/**
 * Pack dummy programs and check the profile of the Debian package.
 * @param pack (const char*)
 * @param dir (const char*)
 * @return (void)
 */
static void test_profile(const char* pack, const char* dir) {
    char bin[600], child[600], jit[600], net[600], deb[600], outdir[600];
    u8 machine = 62;
    OsChild proc;
    int code    = -1;
    Buf profile = {0};
#if defined(__aarch64__)
    machine = 183;
#endif
    snprintf(bin, sizeof bin, "%s/browser", dir);
    snprintf(child, sizeof child, "%s/browser-child", dir);
    snprintf(jit, sizeof jit, "%s/browser-child-jit", dir);
    snprintf(net, sizeof net, "%s/browser-child-net", dir);
    snprintf(outdir, sizeof outdir, "%s/out", dir);
    CHECK(fake_elf(bin, machine) && fake_elf(child, machine) && fake_elf(jit, machine) &&
          fake_elf(net, machine));
    const bool spawned =
        os_spawn((const char*[]){pack, bin, child, jit, net, outdir, NULL}, false, &proc);
    CHECK(spawned);
    CHECK(spawned && os_child_done(&proc, 20000, &code) && code == 0);
    snprintf(deb, sizeof deb, "%s/" APP_PROGRAM "_" APP_VERSION "_amd64.deb", outdir);
    if (!os_exists(deb))
        snprintf(deb, sizeof deb, "%s/" APP_PROGRAM "_" APP_VERSION "_arm64.deb", outdir);
    CHECK(deb_profile(deb, &profile));
    CHECK(has(buf_str(&profile), "browser-child"));
    CHECK(has(buf_str(&profile), "browser-child-jit"));
    CHECK(has(buf_str(&profile), "browser-child-net"));
    CHECK(has(buf_str(&profile), "/usr{,/local}/lib/" APP_PROGRAM "/browser-child{,-jit,-net}"));
    CHECK(has(buf_str(&profile), "userns"));
    CHECK(has(buf_str(&profile), "abi <abi/4.0>"));
    CHECK(!has(buf_str(&profile), "flags=(unconfined)"));
    CHECK(has(buf_str(&profile), "dbus"));
    CHECK(has(buf_str(&profile), "/dev/snd"));
    CHECK(has(buf_str(&profile), "/dev/video"));
    CHECK(has(buf_str(&profile), "/dev/dri"));
    CHECK(has(buf_str(&profile), "pulse"));
    buf_free(&profile);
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
        test_profile(pack, dir);
    CHECK(scratch_free(dir));
    TEST_DONE();
}
