#include "internal.h"

/**
 * Run native code of a tool in the realm of a page or in one of its isolated worlds; see
 * web_tool_run.
 * @param p (Page*)
 * @param w (Web*) of p, or web_world() of that
 * @param fn (void (*)(Web* w, JSContext* cx, void* ud))
 * @param ud (void*)
 * @return (void)
 */
void page_call_in(Page* p, Web* w, void (*fn)(Web* w, JSContext* cx, void* ud), void* ud) {
    engine_enter(p->b);
    prof_enter(PROF_SCRIPT);
    web_tool_run(w, fn, ud);
    prof_leave();
    engine_leave(p->b);
}

/**
 * Give the script of a browser that stands still, or stood still, its whole time again.
 * @param b (Browser*)
 * @return (void)
 */
void browser_time_anew(Browser* b) {
    if (b->task_start)
        b->task_start = now_ms();
}
