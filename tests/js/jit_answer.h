#ifndef JIT_ANSWER_H
#define JIT_ANSWER_H
#include "../../src/js/jit.h"
#include "../test.h"
#include "js.h"
#include <math.h>
#include <stdlib.h>

#define PRELUDE                                                                                    \
    "let h = 0; const add = s => { s = String(s); for (let j = 0; j < s.length; j++) h = (h * 31 " \
    "+ s.charCodeAt(j)) | 0 };\n"

typedef struct Run {
    int threshold;
    f64 limit;
    size_t memory;
    bool poll;
    u32 collect;
    u32 stop_after;
    bool again;
    JSRuntime* rt;
    f64 deadline;
    u32 asked;
} Run;

/**
 * Interrupt function: tell whether to stop.
 * @param ud (void*) the Run
 * @return (bool)
 */
static bool run_asked(void* ud) {
    Run* r = ud;
    r->asked++;
    if (r->poll)
        js_poll_soon(r->rt);
    if (r->collect && r->asked % r->collect == 0 && r->asked / r->collect < 200)
        js_gc(r->rt);
    return (r->stop_after && r->asked >= r->stop_after) || (r->limit && cpu_ms() > r->deadline);
}

/**
 * Run a program in a runtime of its own; what it left in h, or what it threw, as text.
 * @param src (Str)
 * @param run (Run)
 * @param out (Arena*)
 * @return (Str) NULL when it was stopped
 */
static Str answer(Str src, Run run, Arena* out) {
    JSRuntime* rt = js_runtime_new();
    JSContext* cx = js_context_new(rt);
    int saved     = jit_threshold;
    if (saved)
        jit_threshold = run.threshold;
    jit_window   = 0;
    run.rt       = rt;
    run.deadline = cpu_ms() + run.limit;
    js_set_interrupt(rt, run_asked, &run);
    js_set_memory_limit(rt, run.memory ? run.memory : 256u << 20);
    JSValue v    = js_eval(cx, src, S("t.js"), 1, 0);
    bool stopped = v == JS_EXCEPTION && js_stopped(cx);
    if (v == JS_EXCEPTION)
        v = js_take_exception(cx);
    js_run_jobs(rt);
    stopped |= run.limit && cpu_ms() > run.deadline;
    js_set_memory_limit(rt, 256u << 20);
    if (run.again) {
        js_set_interrupt(rt, NULL, NULL);
        stopped = false;
        v       = js_eval(cx, S("let i_ = 0; while (i_ < 2) i_++; i_"), S("h.js"), 1, 0);
    } else if (!js_is_cell(v))
        v = js_eval(cx, S("h"), S("h.js"), 1, 0);
    Str s         = stopped || v == JS_EXCEPTION ? (Str){0} : js_to_str(cx, v, out);
    jit_threshold = saved;
    js_context_free(cx);
    js_runtime_free(rt);
    return s;
}

#endif
