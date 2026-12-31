#ifndef SHELL_PRINTER_H
#define SHELL_PRINTER_H
#include <stdbool.h>

typedef struct Printer {
    char *id, *name;
    bool chosen;
} Printer;

typedef struct PrinterList {
    Printer* p;
    int n;
} PrinterList;

typedef struct PrintJob {
    const char *printer, *title, *file;
    float w, h;
    int copies;
    bool two_sided, landscape;
} PrintJob;

typedef struct PrinterOps {
    bool (*list)(PrinterList* out);
    bool (*send)(const PrintJob* job);
    bool (*letter)(void);
} PrinterOps;

const PrinterOps* printer_system(void);
bool printer_letter(void);
void printers_free(PrinterList* l);
#endif
