#ifndef WEBGPU_LAB_H
#define WEBGPU_LAB_H
#include "engine.h"
#include "../test.h"
#include "server.h"
#include <unistd.h>

/**
 * Evaluate a script in a page and return the result as text; valid until the next call.
 * @param p (Page*)
 * @param js (const char*)
 * @return (Str)
 */
static Str ev(Page* p, const char* js) {
    static Buf b;
    b.n = 0;
    page_eval(p, str_c(js), &b);
    return buf_str(&b);
}

/**
 * Load the page of the tests from a host.
 * @param b (Browser*)
 * @param host (const char*)
 * @return (Page*)
 */
static Page* open_lab(Browser* b, const char* host) {
    Page* p = page_new(b, &(PageHost){0}, 400, 300, 1);
    Buf u   = {0};
    buf_printf(&u, "http://%s:%d/", host, srv_port);
    page_navigate(p, buf_str(&u));
    page_run(p, 10000);
    buf_free(&u);
    return p;
}

/**
 * Run an async function of script and return what it gives as text; the page has say() and out.
 * @param p (Page*)
 * @param js (const char*) an expression that is a promise
 * @return (Str)
 */
static inline Str wait_for(Page* p, const char* js) {
    Buf b = {0};
    buf_printf(&b, "say(async () => %s)", js);
    buf_putc(&b, 0);
    ev(p, b.p);
    buf_free(&b);
    for (const f64 end = now_ms() + 30000; now_ms() < end;) {
        page_step(p, 50);
        if (ev(p, "out").n)
            break;
        usleep(1000);
    }
    return ev(p, "out");
}
#endif
