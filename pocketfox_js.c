/*
 * pocketfox_js.c - engine-neutral JavaScript wrapper for PocketFox
 *
 * Backed by QuickJS (third_party/quickjs). This is the only file in the
 * browser that includes engine headers.
 *
 * Own code is C89:
 *   -std=c89 -pedantic -Wdeclaration-after-statement -Wvla
 * with the engine headers taken as system headers
 * (-isystem third_party/quickjs), because quickjs.h itself is C99.
 * "inline" is mapped to the GNU spelling below so quickjs.h parses in
 * C89 mode.
 *
 * Layout (for whoever adds the DOM bindings):
 *   - pf_def_func() registers one native function on an object. Every
 *     native (console.*, setTimeout, ...) goes through it.
 *   - natives get the owning PfJs back with JS_GetContextOpaque(ctx).
 *   - pf_enter()/pf_leave() bracket every entry into the engine (stack
 *     top, time budget, re-entrancy guard); pf_take_exception() turns the
 *     pending exception into a PF_JS_* code plus text.
 *   A public hook API (pf_js_register_function() with opaque value
 *   handles) would be a thin layer over these three pieces.
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#if defined(__GNUC__) && defined(__STRICT_ANSI__) && \
    !(defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L)
#define inline __inline__
#endif
#include "quickjs.h"

#ifdef __APPLE__
#include <mach/mach_time.h>
#else
#include <sys/time.h>
#endif

#include "pocketfox_js.h"

#ifndef PF_JS_ENGINE_VERSION
#define PF_JS_ENGINE_VERSION "2026-06-04"
#endif

/* HTML timer rules: nested timers and intervals are clamped to 4 ms. */
#define PF_TIMER_CLAMP_MS    4.0
#define PF_TIMER_CLAMP_NEST  5
#define PF_TIMER_MAX_MS      2147483647.0

/* Largest script text pf_js_eval() accepts. */
#define PF_JS_MAX_SRC        ((size_t)256 * 1024 * 1024)

typedef struct PfTimer {
    struct PfTimer *next;
    int id;
    unsigned long seq;       /* creation order, tie-break for equal due */
    unsigned long round;     /* last pf_js_run_due() round that ran it */
    double due;              /* on the pf_js_now_ms() clock */
    double interval;         /* < 0 for setTimeout */
    int nest;
    int running;
    int cancelled;           /* cleared while running: free afterwards */
    int argc;
    JSValue func;            /* function, or string to eval */
    JSValue *argv;
} PfTimer;

struct PfJs {
    JSRuntime *rt;
    JSContext *ctx;
    unsigned max_ms;
    double deadline;         /* 0 = none */
    int timed_out;
    int alloc_failed;        /* an allocation was refused during this run */
    int busy;
    PfJsConsoleFn console_fn;
    void *console_ctx;
    PfTimer *timers;
    int next_timer_id;
    unsigned long next_seq;
    unsigned long round;
    int in_pump;
    double pump_now;
    int cur_nest;
    void *host;              /* binding layer's pointer (pf_js_set_host) */
    size_t mem_limit;        /* 0 = none */
    size_t mem_used;         /* copy of the engine's malloc_size */
    int compiling;           /* inside pf_js_compile_begin/_end: no cap */
};

/* ------------------------------------------------------------------ */
/* small helpers                                                       */

double pf_js_now_ms(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0)
        mach_timebase_info(&tb);
    return (double)mach_absolute_time() * (double)tb.numer /
           (double)tb.denom / 1000000.0;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec * 1000.0 + (double)tv.tv_usec / 1000.0;
#endif
}

const char *pf_js_engine_version(void)
{
    return "QuickJS " PF_JS_ENGINE_VERSION;
}

/* bounded string builder over a caller buffer; always NUL-terminated */
typedef struct {
    char *p;
    size_t cap;
    size_t len;
} PfBuf;

static void pf_buf_init(PfBuf *b, char *p, size_t cap)
{
    b->p = p;
    b->cap = (p != NULL) ? cap : 0;
    b->len = 0;
    if (b->cap > 0)
        b->p[0] = '\0';
}

static void pf_buf_add(PfBuf *b, const char *s, size_t n)
{
    size_t room;
    if (b->cap == 0)
        return;
    room = b->cap - 1 - b->len;
    if (n > room)
        n = room;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

static void pf_buf_adds(PfBuf *b, const char *s)
{
    pf_buf_add(b, s, strlen(s));
}

static int pf_starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* ------------------------------------------------------------------ */
/* allocator                                                           */
/*
 * The engine gets its memory through these three functions instead of
 * its built-in ones, for two reasons: the wrapper learns that an
 * allocation was refused (so an out-of-memory failure is reported as
 * PF_JS_NOMEM even when the engine surfaces it as some other error), and
 * the accounting does not depend on malloc_size()/malloc_usable_size().
 * Each block carries its size in a 16-byte header, which also keeps
 * malloc's 16-byte alignment.
 */

#define PF_HDR 16

static size_t pf_block_size(const void *ptr)
{
    size_t n;
    memcpy(&n, (const char *)ptr - PF_HDR, sizeof(n));
    return n;
}

static void *pf_block_start(void *base, size_t size)
{
    memcpy(base, &size, sizeof(size));
    return (char *)base + PF_HDR;
}

static void *pf_alloc_fail(JSMallocState *s)
{
    ((PfJs *)s->opaque)->alloc_failed = 1;
    return NULL;
}

/* 1 if the engine may grow to new_size bytes now */
static int pf_within_limit(JSMallocState *s, size_t new_size)
{
    return new_size <= s->malloc_limit || ((PfJs *)s->opaque)->compiling;
}

static void pf_note_size(JSMallocState *s)
{
    ((PfJs *)s->opaque)->mem_used = s->malloc_size;
}

static void *pf_malloc(JSMallocState *s, size_t size)
{
    void *base;
    if (size > (size_t)-1 - PF_HDR ||
        size + PF_HDR > (size_t)-1 - s->malloc_size ||
        !pf_within_limit(s, s->malloc_size + size + PF_HDR))
        return pf_alloc_fail(s);
    base = malloc(size + PF_HDR);
    if (base == NULL)
        return pf_alloc_fail(s);
    s->malloc_count++;
    s->malloc_size += size + PF_HDR;
    pf_note_size(s);
    return pf_block_start(base, size);
}

static void pf_free(JSMallocState *s, void *ptr)
{
    if (ptr == NULL)
        return;
    s->malloc_count--;
    s->malloc_size -= pf_block_size(ptr) + PF_HDR;
    pf_note_size(s);
    free((char *)ptr - PF_HDR);
}

static void *pf_realloc(JSMallocState *s, void *ptr, size_t size)
{
    size_t old_size;
    void *base;

    if (ptr == NULL)
        return (size == 0) ? NULL : pf_malloc(s, size);
    if (size == 0) {
        pf_free(s, ptr);
        return NULL;
    }
    old_size = pf_block_size(ptr);
    if (size > old_size) {
        if (size > (size_t)-1 - PF_HDR ||
            size - old_size > (size_t)-1 - s->malloc_size ||
            !pf_within_limit(s, s->malloc_size + (size - old_size)))
            return pf_alloc_fail(s);
    }
    base = realloc((char *)ptr - PF_HDR, size + PF_HDR);
    if (base == NULL)
        return pf_alloc_fail(s);
    s->malloc_size = s->malloc_size - old_size + size;
    pf_note_size(s);
    return pf_block_start(base, size);
}

static size_t pf_usable_size(const void *ptr)
{
    return (ptr != NULL) ? pf_block_size(ptr) : 0;
}

static const JSMallocFunctions pf_malloc_funcs = {
    pf_malloc, pf_free, pf_realloc, pf_usable_size
};

static int pf_interrupt_handler(JSRuntime *rt, void *opaque)
{
    PfJs *js = (PfJs *)opaque;
    (void)rt;
    if (js->timed_out)
        return 1;
    if (js->deadline > 0.0 && pf_js_now_ms() >= js->deadline) {
        js->timed_out = 1;
        return 1;
    }
    return 0;
}

/* Start one bounded run of script code. */
static void pf_enter(PfJs *js)
{
    JS_UpdateStackTop(js->rt);
    js->timed_out = 0;
    js->alloc_failed = 0;
    js->deadline = (js->max_ms > 0) ? pf_js_now_ms() + (double)js->max_ms
                                    : 0.0;
}

static void pf_leave(PfJs *js)
{
    js->deadline = 0.0;
}

/*
 * Consume the pending exception. Writes "Name: message\n<stack>" into
 * err (may be NULL) and returns the matching PF_JS_* error code.
 */
static int pf_take_exception(PfJs *js, char *err, size_t errsz)
{
    JSContext *ctx = js->ctx;
    JSValue exc = JS_GetException(ctx);
    JSValue stack;
    const char *msg = NULL;
    const char *stk = NULL;
    size_t n;
    int code = PF_JS_ERROR;
    char num[64];
    PfBuf b;

    pf_buf_init(&b, err, errsz);

    msg = JS_ToCString(ctx, exc);
    if (msg == NULL) {
        /* not convertible (e.g. a thrown Symbol) or no memory to do it */
        JSValue e2 = JS_GetException(ctx); /* drop the secondary error */
        JS_FreeValue(ctx, e2);
    }
    if (JS_IsError(ctx, exc)) {
        stack = JS_GetPropertyStr(ctx, exc, "stack");
        if (JS_IsException(stack)) {
            JSValue e2 = JS_GetException(ctx);
            JS_FreeValue(ctx, e2);
        } else if (JS_IsString(stack)) {
            stk = JS_ToCString(ctx, stack);
        }
        JS_FreeValue(ctx, stack);
    }

    if (js->timed_out) {
        code = PF_JS_TIMEOUT;
        sprintf(num, "%u", js->max_ms);
        pf_buf_adds(&b, "Error: script interrupted, exceeded the ");
        pf_buf_adds(&b, num);
        pf_buf_adds(&b, " ms time limit");
    } else if (js->alloc_failed) {
        /* With a full heap the engine may fail to build its own
           "out of memory" Error (it throws null) or trip over the
           failed allocation somewhere else and report an unrelated
           error. The refused allocation is the real cause. */
        code = PF_JS_NOMEM;
        pf_buf_adds(&b, "InternalError: out of memory");
        if (msg != NULL && !JS_IsNull(exc) &&
            !pf_starts_with(msg, "InternalError: out of memory")) {
            pf_buf_adds(&b, " (then: ");
            pf_buf_adds(&b, msg);
            pf_buf_adds(&b, ")");
        }
    } else if (msg == NULL) {
        pf_buf_adds(&b, "uncaught exception (value has no string form)");
    } else {
        pf_buf_adds(&b, msg);
    }
    if (stk != NULL) {
        n = strlen(stk);
        while (n > 0 && (stk[n - 1] == '\n' || stk[n - 1] == ' '))
            n--;
        if (n > 0) {
            pf_buf_adds(&b, "\n");
            pf_buf_add(&b, stk, n);
        }
    }

    if (msg != NULL)
        JS_FreeCString(ctx, msg);
    if (stk != NULL)
        JS_FreeCString(ctx, stk);
    JS_FreeValue(ctx, exc);
    if (code == PF_JS_NOMEM)
        JS_RunGC(js->rt);
    return code;
}

static void pf_console_emit(PfJs *js, int level, const char *msg, size_t len)
{
    if (js->console_fn != NULL)
        js->console_fn(js->console_ctx, level, msg, len);
}

static void pf_console_emits(PfJs *js, int level, const char *msg)
{
    pf_console_emit(js, level, msg, strlen(msg));
}

/* Report the pending exception to the console as "Uncaught ...". */
static int pf_report_uncaught(PfJs *js)
{
    char buf[1024];
    int code;
    strcpy(buf, "Uncaught ");
    code = pf_take_exception(js, buf + 9, sizeof(buf) - 9);
    pf_console_emits(js, PF_JS_CONSOLE_ERROR, buf);
    return code;
}

/*
 * Run promise jobs until the queue is empty or the time budget is gone.
 * Returns PF_JS_OK or PF_JS_TIMEOUT. A job that throws is reported to the
 * console and does not stop the others.
 */
static int pf_drain_jobs(PfJs *js)
{
    JSContext *jctx;
    int r;

    for (;;) {
        r = JS_ExecutePendingJob(js->rt, &jctx);
        if (r == 0)
            return PF_JS_OK;
        if (r < 0) {
            if (pf_report_uncaught(js) == PF_JS_TIMEOUT)
                return PF_JS_TIMEOUT;
        }
        if (pf_interrupt_handler(js->rt, js))
            return PF_JS_TIMEOUT;
    }
}

/* ------------------------------------------------------------------ */
/* compiling under a memory limit                                      */
/*
 * The engine's compiler does not survive running out of memory half way:
 * it does not check every buffer it grows, and then reads bytecode that was
 * never written (seen as a crash in resolve_variables() when a script was
 * compiled on a full heap). So a compile must never see a refused
 * allocation:
 *   - it is not started unless the heap has room for it (a compile needs
 *     working memory in proportion to the source), and
 *   - while it runs the cap is lifted; what it over-uses is bounded by the
 *     source size and almost all of it is freed again when it ends.
 * This covers every compile the host starts (scripts, string timers,
 * scripts that scripts insert). eval() and new Function() called by page
 * script are compiled inside the engine and are not covered.
 */
#define PF_COMPILE_BASE    (256 * 1024)
#define PF_COMPILE_FACTOR  8

int pf_js_compile_begin(PfJs *js, size_t len)
{
    size_t need;
    int pass;

    if (js == NULL)
        return 0;
    if (js->mem_limit > 0) {
        if (len > ((size_t)-1 - PF_COMPILE_BASE) / PF_COMPILE_FACTOR) {
            need = (size_t)-1;
        } else {
            need = PF_COMPILE_BASE + len * PF_COMPILE_FACTOR;
        }
        for (pass = 0; ; pass++) {
            if (js->mem_used <= js->mem_limit &&
                need <= js->mem_limit - js->mem_used)
                break;
            if (pass == 1) {
                js->alloc_failed = 1;
                JS_ThrowOutOfMemory(js->ctx);
                return 0;
            }
            JS_RunGC(js->rt);
        }
    }
    js->compiling++;
    return 1;
}

void pf_js_compile_end(PfJs *js)
{
    if (js != NULL && js->compiling > 0)
        js->compiling--;
}

/* JS_Eval() of a whole script, compiled under the rules above. */
static JSValue pf_eval_script(PfJs *js, const char *src, size_t len,
                              const char *filename)
{
    JSValue fn;

    if (!pf_js_compile_begin(js, len))
        return JS_EXCEPTION;
    fn = JS_Eval(js->ctx, src, len, filename,
                 JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    pf_js_compile_end(js);
    if (JS_IsException(fn))
        return fn;
    return JS_EvalFunction(js->ctx, fn);
}

/* ------------------------------------------------------------------ */
/* console                                                             */

static JSValue pf_fn_console(JSContext *ctx, JSValueConst this_val,
                             int argc, JSValueConst *argv, int magic)
{
    PfJs *js = (PfJs *)JS_GetContextOpaque(ctx);
    char *buf = NULL;
    char *nbuf;
    size_t len = 0;
    size_t cap = 0;
    size_t slen;
    const char *s;
    int i;

    (void)this_val;
    for (i = 0; i < argc; i++) {
        s = JS_ToCStringLen(ctx, &slen, argv[i]);
        if (s == NULL) {
            js_free(ctx, buf);
            return JS_EXCEPTION;
        }
        if (len + slen + 2 > cap) {
            cap = (len + slen + 2) * 2;
            nbuf = (char *)js_realloc(ctx, buf, cap);
            if (nbuf == NULL) {
                JS_FreeCString(ctx, s);
                js_free(ctx, buf);
                return JS_EXCEPTION;
            }
            buf = nbuf;
        }
        if (i > 0)
            buf[len++] = ' ';
        memcpy(buf + len, s, slen);
        len += slen;
        buf[len] = '\0';
        JS_FreeCString(ctx, s);
    }
    pf_console_emit(js, magic, (buf != NULL) ? buf : "", len);
    js_free(ctx, buf);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* timers                                                              */

static void pf_timer_unlink(PfJs *js, PfTimer *t)
{
    PfTimer **pp;
    for (pp = &js->timers; *pp != NULL; pp = &(*pp)->next) {
        if (*pp == t) {
            *pp = t->next;
            t->next = NULL;
            return;
        }
    }
}

static void pf_timer_free(PfJs *js, PfTimer *t)
{
    int i;
    JS_FreeValue(js->ctx, t->func);
    for (i = 0; i < t->argc; i++)
        JS_FreeValue(js->ctx, t->argv[i]);
    js_free(js->ctx, t->argv);
    js_free(js->ctx, t);
}

/* setTimeout (magic 0) / setInterval (magic 1) */
static JSValue pf_fn_set_timer(JSContext *ctx, JSValueConst this_val,
                               int argc, JSValueConst *argv, int magic)
{
    PfJs *js = (PfJs *)JS_GetContextOpaque(ctx);
    PfTimer *t;
    double delay = 0.0;
    double now;
    int nargs;
    int i;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "timer callback required");
    if (argc > 1 && JS_ToFloat64(ctx, &delay, argv[1]) < 0)
        return JS_EXCEPTION;
    if (!(delay >= 0.0))             /* also catches NaN */
        delay = 0.0;
    if (delay > PF_TIMER_MAX_MS)
        delay = PF_TIMER_MAX_MS;

    t = (PfTimer *)js_malloc(ctx, sizeof(*t));
    if (t == NULL)
        return JS_EXCEPTION;
    memset(t, 0, sizeof(*t));
    nargs = (argc > 2) ? argc - 2 : 0;
    t->argv = NULL;
    if (nargs > 0) {
        t->argv = (JSValue *)js_malloc(ctx, sizeof(JSValue) * (size_t)nargs);
        if (t->argv == NULL) {
            js_free(ctx, t);
            return JS_EXCEPTION;
        }
    }
    if (JS_IsFunction(ctx, argv[0])) {
        t->func = JS_DupValue(ctx, argv[0]);
    } else {
        /* setTimeout("code", ms): keep the source text, eval when due */
        t->func = JS_ToString(ctx, argv[0]);
        if (JS_IsException(t->func)) {
            js_free(ctx, t->argv);
            js_free(ctx, t);
            return JS_EXCEPTION;
        }
    }
    for (i = 0; i < nargs; i++)
        t->argv[i] = JS_DupValue(ctx, argv[i + 2]);
    t->argc = nargs;

    t->nest = js->in_pump ? js->cur_nest + 1 : 0;
    if ((magic == 1 || t->nest > PF_TIMER_CLAMP_NEST) &&
        delay < PF_TIMER_CLAMP_MS)
        delay = PF_TIMER_CLAMP_MS;
    now = js->in_pump ? js->pump_now : pf_js_now_ms();
    t->due = now + delay;
    t->interval = (magic == 1) ? delay : -1.0;
    t->seq = js->next_seq++;
    t->id = js->next_timer_id++;
    if (js->next_timer_id <= 0)
        js->next_timer_id = 1;
    t->next = js->timers;
    js->timers = t;
    return JS_NewInt32(ctx, t->id);
}

/* clearTimeout / clearInterval (same id space, as in browsers) */
static JSValue pf_fn_clear_timer(JSContext *ctx, JSValueConst this_val,
                                 int argc, JSValueConst *argv, int magic)
{
    PfJs *js = (PfJs *)JS_GetContextOpaque(ctx);
    PfTimer *t;
    int id = 0;

    (void)this_val;
    (void)magic;
    if (argc < 1 || JS_ToInt32(ctx, &id, argv[0]) < 0) {
        /* clearTimeout(garbage) is a silent no-op in browsers */
        JSValue e = JS_GetException(ctx);
        JS_FreeValue(ctx, e);
        return JS_UNDEFINED;
    }
    for (t = js->timers; t != NULL; t = t->next) {
        if (t->id == id) {
            if (t->running) {
                t->cancelled = 1;
            } else {
                pf_timer_unlink(js, t);
                pf_timer_free(js, t);
            }
            break;
        }
    }
    return JS_UNDEFINED;
}

/* Earliest timer runnable in this round, or NULL. */
static PfTimer *pf_timer_pick(PfJs *js, double now_ms, unsigned long max_seq)
{
    PfTimer *t;
    PfTimer *best = NULL;
    for (t = js->timers; t != NULL; t = t->next) {
        if (t->due > now_ms || t->seq >= max_seq || t->round == js->round)
            continue;
        if (best == NULL || t->due < best->due ||
            (t->due == best->due && t->seq < best->seq))
            best = t;
    }
    return best;
}

double pf_js_next_timer_delay(PfJs *js)
{
    PfTimer *t;
    double best = 0.0;
    double d;
    int have = 0;

    if (js == NULL)
        return -1.0;
    for (t = js->timers; t != NULL; t = t->next) {
        if (!have || t->due < best) {
            best = t->due;
            have = 1;
        }
    }
    if (!have)
        return -1.0;
    d = best - pf_js_now_ms();
    return (d > 0.0) ? d : 0.0;
}

int pf_js_timer_count(PfJs *js)
{
    PfTimer *t;
    int n = 0;
    if (js == NULL)
        return 0;
    for (t = js->timers; t != NULL; t = t->next)
        n++;
    return n;
}

int pf_js_run_due(PfJs *js, double now_ms)
{
    JSContext *ctx;
    PfTimer *t;
    JSValue ret;
    const char *code;
    size_t code_len;
    unsigned long max_seq;
    double start;
    int count = 0;
    int rc;

    if (js == NULL || js->busy)
        return 0;
    ctx = js->ctx;
    js->busy = 1;
    js->in_pump = 1;
    js->pump_now = now_ms;
    js->round++;
    max_seq = js->next_seq;   /* timers created from now on wait a round */
    start = pf_js_now_ms();

    while ((t = pf_timer_pick(js, now_ms, max_seq)) != NULL) {
        if (js->max_ms > 0 && count > 0 &&
            pf_js_now_ms() - start >= (double)js->max_ms)
            break;                      /* out of budget, keep the rest */

        t->round = js->round;
        t->running = 1;
        js->cur_nest = t->nest;
        if (t->interval < 0.0)
            pf_timer_unlink(js, t);     /* one-shot: gone before it runs */

        pf_enter(js);
        if (JS_IsFunction(ctx, t->func)) {
            ret = JS_Call(ctx, t->func, JS_UNDEFINED, t->argc, t->argv);
        } else {
            code = JS_ToCStringLen(ctx, &code_len, t->func);
            if (code != NULL) {
                ret = pf_eval_script(js, code, code_len, "<timer>");
                JS_FreeCString(ctx, code);
            } else {
                ret = JS_EXCEPTION;
            }
        }
        rc = PF_JS_OK;
        if (JS_IsException(ret))
            rc = pf_report_uncaught(js);
        JS_FreeValue(ctx, ret);
        if (rc != PF_JS_TIMEOUT && pf_drain_jobs(js) == PF_JS_TIMEOUT) {
            pf_console_emits(js, PF_JS_CONSOLE_ERROR,
                             "Uncaught Error: promise jobs interrupted, "
                             "exceeded the time limit");
        }
        pf_leave(js);

        t->running = 0;
        if (t->interval >= 0.0 && !t->cancelled) {
            t->due = now_ms + t->interval;
        } else {
            if (t->interval >= 0.0)
                pf_timer_unlink(js, t);
            pf_timer_free(js, t);
        }
        count++;
    }

    js->in_pump = 0;
    js->cur_nest = 0;
    js->busy = 0;
    return count;
}

/* ------------------------------------------------------------------ */
/* setup / eval                                                        */

/* Register one native function as obj.name. Returns 0 or -1. */
static int pf_def_func(JSContext *ctx, JSValueConst obj, const char *name,
                       JSCFunctionMagic *fn, int nargs, int magic)
{
    JSValue f = JS_NewCFunctionMagic(ctx, fn, name, nargs,
                                     JS_CFUNC_generic_magic, magic);
    if (JS_IsException(f))
        return -1;
    return (JS_SetPropertyStr(ctx, obj, name, f) < 0) ? -1 : 0;
}

static int pf_install_globals(PfJs *js)
{
    JSContext *ctx = js->ctx;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue console = JS_NewObject(ctx);
    int r = 0;

    if (JS_IsException(console)) {
        JS_FreeValue(ctx, global);
        return -1;
    }
    r |= pf_def_func(ctx, console, "log", pf_fn_console, 1,
                     PF_JS_CONSOLE_LOG);
    r |= pf_def_func(ctx, console, "info", pf_fn_console, 1,
                     PF_JS_CONSOLE_INFO);
    r |= pf_def_func(ctx, console, "warn", pf_fn_console, 1,
                     PF_JS_CONSOLE_WARN);
    r |= pf_def_func(ctx, console, "error", pf_fn_console, 1,
                     PF_JS_CONSOLE_ERROR);
    r |= pf_def_func(ctx, console, "debug", pf_fn_console, 1,
                     PF_JS_CONSOLE_DEBUG);
    if (JS_SetPropertyStr(ctx, global, "console", console) < 0)
        r = -1;

    r |= pf_def_func(ctx, global, "setTimeout", pf_fn_set_timer, 2, 0);
    r |= pf_def_func(ctx, global, "setInterval", pf_fn_set_timer, 2, 1);
    r |= pf_def_func(ctx, global, "clearTimeout", pf_fn_clear_timer, 1, 0);
    r |= pf_def_func(ctx, global, "clearInterval", pf_fn_clear_timer, 1, 0);
    JS_FreeValue(ctx, global);
    return r;
}

PfJs *pf_js_new(size_t mem_limit_bytes, unsigned max_ms_per_run)
{
    PfJs *js = (PfJs *)calloc(1, sizeof(*js));
    if (js == NULL)
        return NULL;
    js->max_ms = max_ms_per_run;
    js->next_timer_id = 1;
    js->next_seq = 1;

    js->rt = JS_NewRuntime2(&pf_malloc_funcs, js);
    if (js->rt == NULL) {
        free(js);
        return NULL;
    }
    JS_SetMaxStackSize(js->rt, PF_JS_DEFAULT_STACK);
    JS_SetInterruptHandler(js->rt, pf_interrupt_handler, js);
    js->ctx = JS_NewContext(js->rt);
    if (js->ctx == NULL) {
        JS_FreeRuntime(js->rt);
        free(js);
        return NULL;
    }
    JS_SetContextOpaque(js->ctx, js);
    if (pf_install_globals(js) != 0) {
        pf_js_free(js);
        return NULL;
    }
    /* Set the cap last so the built-ins themselves always fit. */
    if (mem_limit_bytes > 0)
        JS_SetMemoryLimit(js->rt, mem_limit_bytes);
    js->mem_limit = mem_limit_bytes;
    return js;
}

void pf_js_free(PfJs *js)
{
    PfTimer *t;
    if (js == NULL)
        return;
    while ((t = js->timers) != NULL) {
        js->timers = t->next;
        pf_timer_free(js, t);
    }
    JS_FreeContext(js->ctx);
    JS_FreeRuntime(js->rt);
    free(js);
}

void pf_js_set_console(PfJs *js, PfJsConsoleFn fn, void *ctx)
{
    if (js == NULL)
        return;
    js->console_fn = fn;
    js->console_ctx = ctx;
}

void pf_js_set_stack_limit(PfJs *js, size_t bytes)
{
    if (js != NULL)
        JS_SetMaxStackSize(js->rt, bytes);
}

int pf_js_eval(PfJs *js, const char *src, size_t len, const char *filename,
               char *err, size_t errsz)
{
    JSValue val;
    char *copy;
    int code = PF_JS_OK;
    PfBuf b;

    pf_buf_init(&b, err, errsz);
    if (js == NULL || (src == NULL && len > 0)) {
        pf_buf_adds(&b, "Error: invalid argument");
        return PF_JS_ERROR;
    }
    if (js->busy) {
        pf_buf_adds(&b, "Error: re-entrant pf_js_eval");
        return PF_JS_BUSY;
    }
    if (len > PF_JS_MAX_SRC) {           /* also keeps len + 1 from wrapping */
        pf_buf_adds(&b, "Error: script too large");
        return PF_JS_ERROR;
    }
    /* The engine needs src[len] == '\0'. */
    copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        pf_buf_adds(&b, "InternalError: out of memory");
        return PF_JS_NOMEM;
    }
    if (len > 0)
        memcpy(copy, src, len);
    copy[len] = '\0';

    js->busy = 1;
    pf_enter(js);
    val = pf_eval_script(js, copy, len,
                         (filename != NULL) ? filename : "<script>");
    free(copy);
    if (JS_IsException(val))
        code = pf_take_exception(js, err, errsz);
    JS_FreeValue(js->ctx, val);

    /* Microtasks run even if the script threw, as in a browser; after a
       timeout they stay queued for the next run. */
    if (code != PF_JS_TIMEOUT && pf_drain_jobs(js) == PF_JS_TIMEOUT &&
        code == PF_JS_OK) {
        code = PF_JS_TIMEOUT;
        pf_buf_adds(&b, "Error: promise jobs interrupted, exceeded the "
                        "time limit");
    }
    pf_leave(js);
    js->busy = 0;
    return code;
}

/* ------------------------------------------------------------------ */
/* extension hooks for the DOM binding layer (see pocketfox_js.h)      */

void *pf_js_engine_ctx(PfJs *js)
{
    return (js != NULL) ? (void *)js->ctx : NULL;
}

void pf_js_set_host(PfJs *js, void *host)
{
    if (js != NULL)
        js->host = host;
}

void *pf_js_host(PfJs *js)
{
    return (js != NULL) ? js->host : NULL;
}

int pf_js_begin(PfJs *js)
{
    if (js == NULL || js->busy)
        return PF_JS_BUSY;
    js->busy = 1;
    pf_enter(js);
    return PF_JS_OK;
}

int pf_js_end(PfJs *js)
{
    int code = PF_JS_OK;
    if (js == NULL)
        return PF_JS_ERROR;
    if (js->timed_out) {
        code = PF_JS_TIMEOUT;        /* jobs stay queued for the next run */
    } else if (pf_drain_jobs(js) == PF_JS_TIMEOUT) {
        code = PF_JS_TIMEOUT;
        pf_console_emits(js, PF_JS_CONSOLE_ERROR,
                         "Uncaught Error: promise jobs interrupted, "
                         "exceeded the time limit");
    }
    pf_leave(js);
    js->busy = 0;
    return code;
}

int pf_js_take_error(PfJs *js, char *err, size_t errsz)
{
    return pf_take_exception(js, err, errsz);
}

int pf_js_report_error(PfJs *js)
{
    return pf_report_uncaught(js);
}

int pf_js_interrupted(PfJs *js)
{
    return (js != NULL && js->timed_out) ? 1 : 0;
}

void pf_js_extend_deadline(PfJs *js, double ms)
{
    if (js != NULL && js->deadline > 0.0 && ms > 0.0)
        js->deadline += ms;
}

void pf_js_console(PfJs *js, int level, const char *msg, size_t len)
{
    if (js != NULL && msg != NULL)
        pf_console_emit(js, level, msg, len);
}
