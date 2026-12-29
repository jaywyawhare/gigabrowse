#include "../src/image/checksum.h"
#include "../src/shell/shell.h"
#include "os.h"
#include <stdio.h>

enum { ZIP_VERSION = 20, ZIP_DEFLATE = 8, PE_AT = 0x3C, PE_X86_64 = 0x8664, PE_ARM64 = 0xAA64 };

/**
 * Append a number, the low byte first.
 * @param b (Buf*)
 * @param v (u32)
 * @param bytes (int)
 * @return (void)
 */
static void put_le(Buf* b, u32 v, int bytes) {
    for (int i = 0; i < bytes; i++)
        buf_putc(b, (char)(v >> 8 * i));
}

/**
 * Append what the head of a file and its line in the list have in common.
 * @param b (Buf*)
 * @param data (Str) the file
 * @param packed (size_t) bytes
 * @param name (Str)
 * @return (void)
 */
static void put_facts(Buf* b, Str data, size_t packed, Str name) {
    enum { NEW_YEAR_1980 = 1 << 5 | 1 };

    put_le(b, ZIP_VERSION, 2);
    put_le(b, 0, 2);
    put_le(b, ZIP_DEFLATE, 2);
    put_le(b, 0, 2);
    put_le(b, NEW_YEAR_1980, 2);
    put_le(b, crc32_ieee(0, data.p, data.n), 4);
    put_le(b, (u32)packed, 4);
    put_le(b, (u32)data.n, 4);
    put_le(b, (u32)name.n, 2);
    put_le(b, 0, 2);
}

/**
 * Add a file to the archive.
 * @param zip (Buf*)
 * @param list (Buf*) the directory of the archive, which goes to its end
 * @param name (Str)
 * @param data (Str)
 * @return (void)
 */
static void add(Buf* zip, Buf* list, Str name, Str data) {
    Buf packed   = {0};
    const u32 at = (u32)zip->n;
    deflate_raw(data, &packed);
    buf_puts(zip, S("PK\3\4"));
    put_facts(zip, data, packed.n, name);
    buf_puts(zip, name);
    buf_puts(zip, buf_str(&packed));
    buf_puts(list, S("PK\1\2"));
    put_le(list, ZIP_VERSION, 2);
    put_facts(list, data, packed.n, name);
    put_le(list, 0, 2);
    put_le(list, 0, 2);
    put_le(list, 0, 2);
    put_le(list, 0, 4);
    put_le(list, at, 4);
    buf_puts(list, name);
    buf_free(&packed);
}

/**
 * Read which processor a program is for.
 * @param exe (Str)
 * @return (const char*) NULL when it is no program for Windows that we make
 */
static const char* processor(Str exe) {
    const u8* p = (const u8*)exe.p;
    if (exe.n < 256 || memcmp(p, "MZ", 2))
        return NULL;
    const size_t at = p[PE_AT] | (size_t)p[PE_AT + 1] << 8;
    if (at + 6 > exe.n || memcmp(p + at, "PE\0\0", 4))
        return NULL;
    const int machine = p[at + 4] | p[at + 5] << 8;
    return machine == PE_X86_64 ? "x86_64" : machine == PE_ARM64 ? "arm64" : NULL;
}

/**
 * Make the package.
 * @param argc (int)
 * @param argv (char**)
 * @return (int)
 */
int main(int argc, char** argv) {
    static const char* const names[] = {APP_NAME "-" APP_VERSION "/" APP_PROGRAM ".exe",
                                        APP_NAME "-" APP_VERSION "/browser-child.exe",
                                        APP_NAME "-" APP_VERSION "/browser-child-jit.exe"};
    Buf file[ARRAY_LEN(names)]       = {0};
    Buf zip = {0}, list = {0};
    char path[1200];
    if (argc != 5 || strlen(argv[4]) > 1000) {
        fprintf(stderr, "usage: pack_zip BINARY CHILD JIT_CHILD DIRECTORY\n");
        return 2;
    }
    for (size_t i = 0; i < ARRAY_LEN(names); i++) {
        if (!file_read(argv[1 + i], &file[i]) || !processor(buf_str(&file[i])) ||
            strcmp(processor(buf_str(&file[i])), processor(buf_str(&file[0]))) != 0) {
            fprintf(stderr, "pack_zip: %s is not there, or not for Windows\n", argv[1 + i]);
            return 1;
        }
        add(&zip, &list, str_c(names[i]), buf_str(&file[i]));
    }
    const u32 at = (u32)zip.n;
    buf_puts(&zip, buf_str(&list));
    buf_puts(&zip, S("PK\5\6"));
    put_le(&zip, 0, 4);
    put_le(&zip, ARRAY_LEN(names), 2);
    put_le(&zip, ARRAY_LEN(names), 2);
    put_le(&zip, (u32)list.n, 4);
    put_le(&zip, at, 4);
    put_le(&zip, 0, 2);
    os_make_dirs(argv[4]);
    snprintf(path, sizeof path, "%s/" APP_PROGRAM "-" APP_VERSION "-windows-%s.zip", argv[4],
             processor(buf_str(&file[0])));
    if (!file_write(path, buf_str(&zip))) {
        fprintf(stderr, "pack_zip: cannot write %s\n", path);
        return 1;
    }
    printf("%s\n", path);
    for (size_t i = 0; i < ARRAY_LEN(names); i++)
        buf_free(&file[i]);
    buf_free(&list);
    buf_free(&zip);
    return 0;
}
