#include "os.h"
#include "printer.h"
#include "shell.h"
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>

typedef struct CupsOption {
    char *name, *value;
} CupsOption;

typedef struct CupsDest {
    char *name, *instance;
    int is_default;
    int num_options;
    CupsOption* options;
} CupsDest;

static struct {
    void* lib;
    int (*get_dests)(CupsDest**);
    void (*free_dests)(int, CupsDest*);
    int (*print_file)(const char*, const char*, const char*, int, CupsOption*);
    int (*add_option)(const char*, const char*, int, CupsOption**);
    void (*free_options)(int, CupsOption*);
} cups;

/**
 * Load CUPS once.
 * @return (bool)
 */
static bool cups_load(void) {
    if (cups.lib)
        return true;
#ifdef __ANDROID__
    return false;
#else
    static const char* const names[] = {"cupsGetDests",  "cupsFreeDests",   "cupsPrintFile",
                                        "cupsAddOption", "cupsFreeOptions", NULL};
    void** to                        = (void**)&cups.get_dests;
    cups.lib                         = dlopen("libcups.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!cups.lib)
        cups.lib = dlopen("libcups.so", RTLD_NOW | RTLD_LOCAL);
    if (!cups.lib)
        return false;
    for (size_t i = 0; names[i]; i++)
        if (!(to[i] = dlsym(cups.lib, names[i]))) {
            dlclose(cups.lib);
            memset(&cups, 0, sizeof cups);
            return false;
        }
    return true;
#endif
}

/**
 * Copy a C string.
 * @param s (const char*) may be NULL
 * @return (char*) never NULL
 */
static char* copy_text(const char* s) { return str_dupz(str_c(s ? s : "")); }

/**
 * List the printers that CUPS knows.
 * @param out (PrinterList*)
 * @return (bool)
 */
static bool list(PrinterList* out) {
    CupsDest* dests = NULL;
    int n           = 0;
    *out            = (PrinterList){0};
    if (!cups_load())
        return false;
    n      = cups.get_dests(&dests);
    out->p = calloc((size_t)MAX(n, 0) + 1, sizeof *out->p);
    if (!out->p) {
        if (dests)
            cups.free_dests(n, dests);
        return false;
    }
    for (int i = 0; dests && i < n; i++) {
        out->p[out->n++] = (Printer){.id     = copy_text(dests[i].name),
                                     .name   = copy_text(dests[i].name),
                                     .chosen = dests[i].is_default != 0};
    }
    if (dests)
        cups.free_dests(n, dests);
    return true;
}

/**
 * Return the CUPS media name of a page size, or NULL.
 * @param w (float) points
 * @param h (float)
 * @return (const char*)
 */
static const char* media_of(float w, float h) {
    enum { SLACK = 3 };

    static const struct {
        float w, h;
        const char* name;
    } papers[] = {{595.28f, 841.89f, "iso_a4_210x297mm"},  {612, 792, "na_letter_8.5x11in"},
                  {612, 1008, "na_legal_8.5x14in"},        {792, 1224, "na_ledger_11x17in"},
                  {841.89f, 1190.55f, "iso_a3_297x420mm"}, {419.53f, 595.28f, "iso_a5_148x210mm"},
                  {297.64f, 419.53f, "iso_a6_105x148mm"},  {498.90f, 708.66f, "iso_b5_176x250mm"}};

    const float pw = MIN(w, h), ph = MAX(w, h);
    for (size_t i = 0; i < ARRAY_LEN(papers); i++)
        if (fabsf(pw - papers[i].w) < SLACK && fabsf(ph - papers[i].h) < SLACK)
            return papers[i].name;
    return NULL;
}

/**
 * Hand a file to the queue of a printer.
 * @param job (const PrintJob*)
 * @return (bool)
 */
static bool send(const PrintJob* job) {
    CupsOption* opt = NULL;
    int n           = 0;
    char copies[16];
    const char* media;
    if (!job || !job->printer || !job->file || !cups_load() || !os_exists(job->file))
        return false;
    snprintf(copies, sizeof copies, "%d", MAX(job->copies, 1));
    n     = cups.add_option("copies", copies, n, &opt);
    media = media_of(job->w, job->h);
    if (media)
        n = cups.add_option("media", media, n, &opt);
    n = cups.add_option("orientation-requested", job->landscape ? "4" : "3", n, &opt);
    n = cups.add_option("sides",
                        !job->two_sided  ? "one-sided"
                        : job->landscape ? "two-sided-short-edge"
                                         : "two-sided-long-edge",
                        n, &opt);
    const int id =
        cups.print_file(job->printer, job->file, job->title ? job->title : "Page", n, opt);
    cups.free_options(n, opt);
    return id > 0;
}

/**
 * Return the printing calls of this system.
 * @return (const PrinterOps*)
 */
const PrinterOps* printer_system(void) {
    static const PrinterOps ops = {.list = list, .send = send, .letter = printer_letter};
    return &ops;
}
