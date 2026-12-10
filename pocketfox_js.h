/*
 * pocketfox_js.h - engine-neutral JavaScript wrapper for PocketFox
 *
 * The rest of the browser includes ONLY this header; it never sees the
 * engine's headers (currently QuickJS, vendored in third_party/quickjs).
 *
 * Thread model: one PfJs per page. A PfJs may be used from any thread, but
 * from only one thread at a time (no internal locking). Calls are not
 * re-entrant: do not call pf_js_eval()/pf_js_run_due() from inside the
 * console callback.
 *
 * Stack: script recursion is limited to PF_JS_DEFAULT_STACK bytes of C
 * stack (measured from the point where pf_js_eval()/pf_js_run_due() is
 * entered), so deep recursion gives a JS "stack overflow" error instead of
 * a crash. The default fits a 512 KB secondary Mac OS X thread; raise it
 * with pf_js_set_stack_limit() when running on the 8 MB main thread.
 *
 * C89-clean: this header and pocketfox_js.c compile with
 *   -std=c89 -pedantic -Wdeclaration-after-statement -Wvla
 */
#ifndef POCKETFOX_JS_H
#define POCKETFOX_JS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PfJs PfJs;

/* Return codes of pf_js_eval(). */
#define PF_JS_OK        0
#define PF_JS_ERROR    (-1)  /* uncaught exception (incl. syntax errors)   */
#define PF_JS_TIMEOUT  (-2)  /* interrupted: ran longer than max_ms_per_run */
#define PF_JS_NOMEM    (-3)  /* an allocation was refused (memory limit)    */
#define PF_JS_BUSY     (-4)  /* re-entrant call, nothing was run            */

/* console levels passed to the console callback */
#define PF_JS_CONSOLE_LOG    0
#define PF_JS_CONSOLE_INFO   1
#define PF_JS_CONSOLE_WARN   2
#define PF_JS_CONSOLE_ERROR  3
#define PF_JS_CONSOLE_DEBUG  4

#define PF_JS_DEFAULT_STACK  (384 * 1024)

/*
 * Console sink. 'msg' is UTF-8, NUL-terminated, 'len' bytes long, with the
 * console.xxx() arguments joined by single spaces. It is only valid during
 * the call. Uncaught errors from timer callbacks and promise jobs are also
 * delivered here, at PF_JS_CONSOLE_ERROR, prefixed with "Uncaught ".
 */
typedef void (*PfJsConsoleFn)(void *ctx, int level, const char *msg,
                              size_t len);

/*
 * Create an engine instance.
 *   mem_limit_bytes : cap on the JS heap (0 = unlimited). A script that
 *                     needs more fails with PF_JS_NOMEM. A script is also
 *                     refused that way, before it is compiled, when less
 *                     than 256 KB + 8 x its length of the heap is free. If the heap is
 *                     still full afterwards (the page keeps its data in
 *                     globals) later runs fail the same way: treat the
 *                     page's scripts as dead and free the PfJs. A single
 *                     oversized request on a healthy heap is recoverable.
 *   max_ms_per_run  : wall-clock budget for one pf_js_eval() call, and for
 *                     each timer callback in pf_js_run_due() (0 = unlimited).
 * Returns NULL if out of memory.
 */
PfJs *pf_js_new(size_t mem_limit_bytes, unsigned max_ms_per_run);
void  pf_js_free(PfJs *js);

void  pf_js_set_console(PfJs *js, PfJsConsoleFn fn, void *ctx);
void  pf_js_set_stack_limit(PfJs *js, size_t bytes);

/*
 * Run one <script>. 'src' need not be NUL-terminated ('len' bytes are
 * copied). 'filename' is used in error messages (NULL = "<script>").
 * Promise jobs (microtasks) queued by the script are drained before
 * returning.
 * A script longer than 256 MB is refused (PF_JS_ERROR).
 *
 * Returns PF_JS_OK, or a negative PF_JS_* code with a NUL-terminated,
 * possibly truncated message in 'err' (if err != NULL && errsz > 0). The
 * message is "Name: text" followed by "\n    at file:line:col" stack
 * lines, so syntax errors carry their line number.
 */
int pf_js_eval(PfJs *js, const char *src, size_t len, const char *filename,
               char *err, size_t errsz);

/*
 * Timers (setTimeout / setInterval / clearTimeout / clearInterval) are kept
 * in a queue that the host pumps:
 *
 *   pf_js_now_ms()            the wrapper's clock, in milliseconds
 *                             (monotonic on Mac OS X).
 *   pf_js_next_timer_delay()  ms until the earliest timer is due (0 if
 *                             already due), or -1.0 if no timer is pending.
 *                             Use it to arm an NSTimer.
 *   pf_js_run_due(js, now)    run every timer due at 'now' (normally
 *                             pf_js_now_ms()), in due-time order, then the
 *                             promise jobs each one queued. Timers created
 *                             while it runs wait for the next call, so it
 *                             always returns. If the callbacks together use
 *                             more than max_ms_per_run, the rest stay queued
 *                             for the next call. Returns the number of
 *                             callbacks run. Errors go to the console
 *                             callback.
 */
double pf_js_now_ms(void);
double pf_js_next_timer_delay(PfJs *js);
int    pf_js_run_due(PfJs *js, double now_ms);

/* Number of pending timers (for tests / diagnostics). */
int    pf_js_timer_count(PfJs *js);

/* Engine name and version, e.g. "QuickJS 2026-06-04". */
const char *pf_js_engine_version(void);

/*
 * ---- Extension hooks for the DOM binding layer (pocketfox_jsdom.c) ----
 *
 * The binding layer is the one other file that talks to the engine
 * directly. These hooks let it share this wrapper's limits (time budget,
 * stack top, re-entrancy guard) and its error reporting instead of
 * duplicating them. The rest of the browser does not need them.
 *
 *   pf_js_engine_ctx()   the engine context (a QuickJS JSContext *). Native
 *                        functions get the PfJs back with
 *                        JS_GetContextOpaque(ctx).
 *   pf_js_set_host()     one opaque pointer for the binding layer
 *   pf_js_host()         (the page object); never touched by the wrapper.
 *   pf_js_begin()        start one bounded host -> script entry (an event
 *                        dispatch, a network completion). Returns PF_JS_OK,
 *                        or PF_JS_BUSY if script is already running (then
 *                        do not call pf_js_end()).
 *   pf_js_end()          finish it: drains promise jobs. Returns PF_JS_OK or
 *                        PF_JS_TIMEOUT.
 *   pf_js_take_error()   consume the pending engine exception; same text
 *                        and return codes as the 'err' of pf_js_eval().
 *   pf_js_report_error() consume it and send it to the console callback as
 *                        "Uncaught ...". Returns the PF_JS_* code.
 *   pf_js_interrupted()  1 if the current run has hit its time limit (the
 *                        pending exception must then be passed on, not
 *                        swallowed).
 *   pf_js_extend_deadline() give the current run 'ms' more time; used after
 *                        a host callback that blocked on the user (alert).
 *   pf_js_console()      send one message to the console callback.
 *   pf_js_compile_begin() / pf_js_compile_end()
 *                        bracket a compile of 'len' bytes of source that the
 *                        binding layer starts itself (JS_Eval with
 *                        JS_EVAL_FLAG_COMPILE_ONLY). begin returns 0, with an
 *                        out-of-memory exception pending, if the heap has no
 *                        room for it (do not call end then); otherwise 1,
 *                        and the memory cap is lifted until end. The engine's
 *                        compiler can crash if an allocation fails half way,
 *                        so no compile may run without this.
 */
void *pf_js_engine_ctx(PfJs *js);
void  pf_js_set_host(PfJs *js, void *host);
void *pf_js_host(PfJs *js);
int   pf_js_begin(PfJs *js);
int   pf_js_end(PfJs *js);
int   pf_js_take_error(PfJs *js, char *err, size_t errsz);
int   pf_js_report_error(PfJs *js);
int   pf_js_interrupted(PfJs *js);
void  pf_js_extend_deadline(PfJs *js, double ms);
void  pf_js_console(PfJs *js, int level, const char *msg, size_t len);
int   pf_js_compile_begin(PfJs *js, size_t len);
void  pf_js_compile_end(PfJs *js);

#ifdef __cplusplus
}
#endif

#endif /* POCKETFOX_JS_H */
