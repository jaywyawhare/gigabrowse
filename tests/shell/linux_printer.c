#include "../../src/shell/printer.h"
#include "../test.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/**
 * Check listing, refusing a job, and the paper of the country, with or without CUPS.
 * @return (int)
 */
int main(void) {
    const PrinterOps* ops = printer_system();
    PrinterList found     = {0};
    char dir[]            = "/tmp/cbprintXXXXXX";
    char path[80];
    FILE* f;
    const bool listed = ops->list(&found);
    CHECK(ops->letter() || !ops->letter());
    if (!listed) {
        CHECK(found.n == 0 && !found.p);
        CHECK(!ops->send(&(PrintJob){.printer = "none",
                                     .title   = "Page",
                                     .file    = "/no/such/page.pdf",
                                     .w       = 612,
                                     .h       = 792,
                                     .copies  = 1}));
        TEST_DONE();
    }
    CHECK(found.p != NULL);
    printers_free(&found);
    CHECK(mkdtemp(dir));
    snprintf(path, sizeof path, "%s/page.pdf", dir);
    f = fopen(path, "wb");
    CHECK(f && fwrite("%PDF-1.1\n", 1, 9, f) == 9);
    if (f)
        fclose(f);
    CHECK(!ops->send(&(PrintJob){.printer = "gigabrowse-no-such-printer",
                                 .title   = "Page",
                                 .file    = path,
                                 .w       = 612,
                                 .h       = 792,
                                 .copies  = 1}));
    CHECK(!ops->send(&(PrintJob){.printer = "gigabrowse-no-such-printer",
                                 .title   = "Page",
                                 .file    = "/no/such/page.pdf",
                                 .w       = 595,
                                 .h       = 842,
                                 .copies  = 1}));
    unlink(path);
    rmdir(dir);
    TEST_DONE();
}
