#include "os.h"
#include "printer.h"
#include "shell.h"

/**
 * Find no printers.
 * @param out (PrinterList*)
 * @return (bool) false
 */
static bool none(PrinterList* out) { return false; }

/**
 * Refuse a job.
 * @param job (const PrintJob*)
 * @return (bool) false
 */
static bool refuse(const PrintJob* job) { return false; }

/**
 * Return what stands in for the printers.
 * @return (const PrinterOps*)
 */
const PrinterOps* printer_system(void) {
    static const PrinterOps ops = {none, refuse, printer_letter};
    return &ops;
}
