/* SPDX-License-Identifier: MIT
 * Tests for pocketfox_js (JavaScript engine wrapper, QuickJS inside).
 *
 * Build and run from the repo root (see tests/run_js_tests.sh):
 *   sh tests/run_js_tests.sh
 *
 * Written in C89 so it also builds with Tiger's gcc 4.0. The checks under
 * "endianness" are the ones that matter most on PowerPC.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pocketfox_js.h"

static int fails = 0;
static int passes = 0;

/* ---- console capture: every message is appended followed by '\n' ---- */
static char cap[65536];
static size_t cap_len = 0;
static int cap_last_level = -1;
static int cap_count = 0;

static void cap_reset(void) {
    cap_len = 0;
    cap[0] = '\0';
    cap_last_level = -1;
    cap_count = 0;
}

static void on_console(void *ctx, int level, const char *msg, size_t len) {
    (void)ctx;
    if (len != strlen(msg)) {
        printf("  FAIL: console len %lu != strlen %lu\n",
               (unsigned long)len, (unsigned long)strlen(msg));
        fails++;
    }
    if (cap_len + len + 2 < sizeof(cap)) {
        memcpy(cap + cap_len, msg, len);
        cap_len += len;
        cap[cap_len++] = '\n';
        cap[cap_len] = '\0';
    }
    cap_last_level = level;
    cap_count++;
}

static void check(const char *name, int ok) {
    if (ok) {
        printf("  PASS: %s\n", name);
        passes++;
    } else {
        printf("  FAIL: %s\n", name);
        fails++;
    }
}

static int ev(PfJs *js, const char *src, char *err, size_t errsz) {
    return pf_js_eval(js, src, strlen(src), "page.js", err, errsz);
}

/* Evaluate src and compare everything it logged with 'want'. */
static void expect_out(PfJs *js, const char *name, const char *src,
                       const char *want) {
    char err[512];
    int rc;
    cap_reset();
    rc = ev(js, src, err, sizeof(err));
    if (rc != PF_JS_OK) {
        printf("  FAIL: %s: eval error %d: %s\n", name, rc, err);
        fails++;
    } else if (strcmp(cap, want) != 0) {
        printf("  FAIL: %s\n    got:  [%s]\n    want: [%s]\n", name, cap, want);
        fails++;
    } else {
        printf("  PASS: %s\n", name);
        passes++;
    }
}

static void expect_cap(const char *name, const char *want) {
    if (strcmp(cap, want) != 0) {
        printf("  FAIL: %s\n    got:  [%s]\n    want: [%s]\n", name, cap, want);
        fails++;
    } else {
        printf("  PASS: %s\n", name);
        passes++;
    }
}

static int host_is_big_endian(void) {
    unsigned short one = 0x0100;
    return *(unsigned char *)&one;
}

/* ------------------------------------------------------------------ */

static void test_basics(void) {
    PfJs *js = pf_js_new(0, 0);
    char err[256];
    char raw[8];
    int rc;

    printf("basics (%s)\n", pf_js_engine_version());
    check("pf_js_new", js != NULL);
    if (js == NULL) return;
    pf_js_set_console(js, on_console, NULL);

    expect_out(js, "arithmetic", "console.log(1 + 2 * 3)", "7\n");
    expect_out(js, "globals persist (1/2)", "var counter = 41;", "");
    expect_out(js, "globals persist (2/2)", "console.log(++counter)", "42\n");
    expect_out(js, "empty script", "", "");
    expect_out(js, "console joins args with spaces",
               "console.log('a', 1, true, null, undefined, [1,2], {})",
               "a 1 true null undefined 1,2 [object Object]\n");
    expect_out(js, "console.log() with no args", "console.log()", "\n");

    /* src does not have to be NUL-terminated */
    memcpy(raw, "var q=5;", 8);
    rc = pf_js_eval(js, raw, 7, NULL, err, sizeof(err));
    check("unterminated source buffer", rc == PF_JS_OK);
    expect_out(js, "unterminated source ran", "console.log(q)", "5\n");

    /* levels */
    cap_reset();
    ev(js, "console.warn('w')", err, sizeof(err));
    check("console.warn level", cap_last_level == PF_JS_CONSOLE_WARN &&
          strcmp(cap, "w\n") == 0);
    ev(js, "console.error('e')", err, sizeof(err));
    check("console.error level", cap_last_level == PF_JS_CONSOLE_ERROR);
    ev(js, "console.info('i')", err, sizeof(err));
    check("console.info level", cap_last_level == PF_JS_CONSOLE_INFO);
    ev(js, "console.debug('d')", err, sizeof(err));
    check("console.debug level", cap_last_level == PF_JS_CONSOLE_DEBUG);
    ev(js, "console.log('l')", err, sizeof(err));
    check("console.log level", cap_last_level == PF_JS_CONSOLE_LOG);

    /* no console callback: must not crash */
    pf_js_set_console(js, NULL, NULL);
    rc = ev(js, "console.log('into the void')", err, sizeof(err));
    check("console without callback", rc == PF_JS_OK);
    pf_js_set_console(js, on_console, NULL);

    /* NULL / tiny error buffers */
    rc = pf_js_eval(js, "throw 1", 7, "x.js", NULL, 0);
    check("NULL err buffer", rc == PF_JS_ERROR);
    rc = pf_js_eval(js, "throw new Error('long message here')", 36, "x.js",
                    err, 8);
    check("tiny err buffer is truncated and terminated",
          rc == PF_JS_ERROR && strlen(err) == 7 &&
          strcmp(err, "Error: ") == 0);

    expect_out(js, "no Atomics (built with CONFIG_NO_ATOMICS)",
               "console.log(typeof Atomics)", "undefined\n");

    pf_js_free(js);
    pf_js_free(NULL);
    check("free", 1);
}

static void test_es2015(void) {
    PfJs *js = pf_js_new(0, 0);
    printf("ES2015+\n");
    if (js == NULL) { check("pf_js_new", 0); return; }
    pf_js_set_console(js, on_console, NULL);

    expect_out(js, "arrow functions + let/const",
               "const add = (a, b) => a + b; let t = add(2, 3);"
               "{ let t = 100; } console.log(t)", "5\n");
    expect_out(js, "const is read-only",
               "const k = 1; try { k = 2; } catch (e) {"
               " console.log(e instanceof TypeError) }", "true\n");
    expect_out(js, "classes, inheritance, getters, static",
               "class A { constructor(n) { this.n = n; }"
               "  get twice() { return this.n * 2; }"
               "  static make(n) { return new this(n); } }"
               "class B extends A { hi() { return `n=${this.n}`; } }"
               "const b = B.make(21);"
               "console.log(b.twice, b.hi(), b instanceof A)",
               "42 n=21 true\n");
    expect_out(js, "template strings",
               "const who = 'G4'; console.log(`hello ${who} ${1 + 1}\nline2`)",
               "hello G4 2\nline2\n");
    expect_out(js, "destructuring, spread, default args",
               "const [x, , y = 9, ...rest] = [1, 2, undefined, 4, 5];"
               "const { p, q: { r } } = { p: 1, q: { r: 2 } };"
               "function f(a, b = a + 1, ...c) { return [a, b, ...c].join('-'); }"
               "console.log(x, y, rest, p, r, f(1), f(1, 5, 6, 7))",
               "1 9 4,5 1 2 1-2 1-5-6-7\n");
    expect_out(js, "generators and for-of",
               "function* g() { yield 1; yield* [2, 3]; }"
               "let s = 0; for (const v of g()) s += v; console.log(s)",
               "6\n");
    expect_out(js, "Map and Set",
               "const m = new Map([['a', 1]]); m.set('b', 2); m.set(m, 3);"
               "const st = new Set([1, 2, 2, 3, 3, 3]);"
               "console.log(m.size, m.get('b'), m.get(m), st.size,"
               " [...st].join(''), [...m.keys()].length)",
               "3 2 3 3 123 3\n");
    expect_out(js, "Symbol and iterators",
               "const it = { *[Symbol.iterator]() { yield 'x'; yield 'y'; } };"
               "console.log([...it].join(''), typeof Symbol('s'))",
               "xy symbol\n");
    expect_out(js, "JSON round trip",
               "const o = { a: [1, 2.5, -3e-7, true, null], s: 'q\"\\\\\\n\\u00e9',"
               " n: { k: 'v' } };"
               "const j = JSON.stringify(o); const o2 = JSON.parse(j);"
               "console.log(j === JSON.stringify(o2), o2.a[2], o2.n.k,"
               " o2.s.length, j.length)",
               "true -3e-7 v 5 58\n");
    expect_out(js, "JSON.parse error is catchable",
               "try { JSON.parse('{bad') } catch (e) { console.log(e.name) }",
               "SyntaxError\n");
    expect_out(js, "regex: unicode flag, property escapes, named groups",
               "console.log(/^\\p{L}+$/u.test('h\\u00e9llo\\u4e16\\u754c'),"
               " /\\u{1F600}/u.test('\\ud83d\\ude00'),"
               " '\\ud83d\\ude00'.match(/./u)[0].length,"
               " '2026-12-05'.replace(/(?<y>\\d+)-(?<m>\\d+)-(?<d>\\d+)/,"
               " '$<d>/$<m>/$<y>'),"
               " 'aBc'.replace(/b/i, 'X'), 'a1b22'.match(/\\d+/g).join('|'))",
               "true true 2 05/12/2026 aXc 1|22\n");
    expect_out(js, "regex: sticky, lookbehind, case-insensitive unicode",
               "console.log(/(?<=\\$)\\d+/.exec('cost $42')[0],"
               " /\\u00e9/iu.test('\\u00c9'), 'a,b;c'.split(/[,;]/).length)",
               "42 true 3\n");
    expect_out(js, "optional chaining, nullish, exponent, BigInt",
               "const n = null; console.log(n?.x, n ?? 'dflt', 2 ** 10,"
               " (2n ** 64n).toString(), typeof 1n)",
               "undefined dflt 1024 18446744073709551616 bigint\n");
    expect_out(js, "Proxy and Reflect",
               "const pr = new Proxy({}, { get: (t, k) => 'got ' + String(k) });"
               "console.log(pr.foo, Reflect.ownKeys({ a: 1, b: 2 }).join())",
               "got foo a,b\n");
    expect_out(js, "Array and Object helpers",
               "console.log([3, 1, 2].sort().join(''), [1, [2, [3]]].flat(2).length,"
               " Object.entries({ a: 1 }).join(), [1, 2, 3].includes(2),"
               " Array.from({ length: 3 }, (_, i) => i * 2).join(),"
               " 'abc'.padStart(5, '*'), Object.assign({}, { z: 1 }).z)",
               "123 3 a,1 true 0,2,4 **abc 1\n");

    /* Promises: sync code first, then microtasks, all before eval returns */
    expect_out(js, "Promise ordering",
               "Promise.resolve(1).then(v => { console.log('then', v);"
               "  return Promise.reject(new Error('r')); })"
               " .catch(e => console.log('caught', e.message))"
               " .finally(() => console.log('finally'));"
               "console.log('sync')",
               "sync\nthen 1\ncaught r\nfinally\n");
    expect_out(js, "async/await",
               "async function dbl(v) { return v * 2; }"
               "async function main() {"
               "  const a = await dbl(4); console.log('a', a);"
               "  try { await Promise.reject(new TypeError('bad')); }"
               "  catch (e) { console.log(e.name); }"
               "  const all = await Promise.all([dbl(1), dbl(2), 7]);"
               "  console.log(all.join());"
               "  for await (const v of (async function* () { yield 1; yield 2; })())"
               "    console.log('fa', v);"
               "  return 'done'; }"
               "main().then(console.log); console.log('first')",
               "first\na 8\nTypeError\n2,4,7\nfa 1\nfa 2\ndone\n");
    expect_out(js, "eval and Function constructor",
               "console.log(eval('1+1'), new Function('a', 'return a*3')(4))",
               "2 12\n");
    pf_js_free(js);
}

static void test_errors(void) {
    PfJs *js = pf_js_new(0, 0);
    char err[512];
    int rc;
    printf("errors\n");
    if (js == NULL) { check("pf_js_new", 0); return; }
    pf_js_set_console(js, on_console, NULL);

    rc = ev(js, "var a = 1;\nvar b = 2;\nvar c = ;\nvar d = 4;\n",
            err, sizeof(err));
    printf("    syntax error text: %s\n", err);
    check("syntax error returns PF_JS_ERROR", rc == PF_JS_ERROR);
    check("syntax error names SyntaxError", strstr(err, "SyntaxError") != NULL);
    check("syntax error has file and line 3",
          strstr(err, "page.js:3") != NULL);

    rc = ev(js, "function thrower() {\n  throw new RangeError('nope');\n}\n"
                "\nthrower();\n", err, sizeof(err));
    printf("    runtime error text: %s\n", err);
    check("runtime error message",
          rc == PF_JS_ERROR && strncmp(err, "RangeError: nope", 16) == 0);
    check("runtime error stack has throw line 2 and call line 5",
          strstr(err, "page.js:2") != NULL && strstr(err, "page.js:5") != NULL);

    rc = ev(js, "undefinedFunction()", err, sizeof(err));
    check("ReferenceError", rc == PF_JS_ERROR &&
          strstr(err, "ReferenceError") != NULL);

    rc = ev(js, "throw 'plain string'", err, sizeof(err));
    check("throwing a non-Error value", rc == PF_JS_ERROR &&
          strcmp(err, "plain string") == 0);
    rc = ev(js, "throw null", err, sizeof(err));
    check("throw null is a plain error, not out-of-memory",
          rc == PF_JS_ERROR && strcmp(err, "null") == 0);
    rc = ev(js, "throw Symbol('s')", err, sizeof(err));
    check("throwing a Symbol (no string form) is a plain error",
          rc == PF_JS_ERROR && strstr(err, "uncaught exception") != NULL);
    rc = ev(js, "throw { toString() { throw 1; } }", err, sizeof(err));
    check("exception whose toString throws", rc == PF_JS_ERROR);

    rc = ev(js, "function deep(n) { return deep(n + 1) + 1; }\ndeep(0)",
            err, sizeof(err));
    check("infinite recursion gives stack overflow error, not a crash",
          rc == PF_JS_ERROR && strstr(err, "stack overflow") != NULL);

    /* a script error still lets queued promise jobs run */
    cap_reset();
    rc = ev(js, "Promise.resolve().then(() => console.log('job ran'));"
                "throw new Error('x')", err, sizeof(err));
    check("microtasks run after a throwing script",
          rc == PF_JS_ERROR && strcmp(cap, "job ran\n") == 0);

    expect_out(js, "engine usable after errors", "console.log('ok')", "ok\n");
    pf_js_free(js);
}

static void test_timers(void) {
    PfJs *js = pf_js_new(0, 0);
    char err[256];
    double base, d;
    int n;
    printf("timers\n");
    if (js == NULL) { check("pf_js_new", 0); return; }
    pf_js_set_console(js, on_console, NULL);

    check("no timers: delay is -1", pf_js_next_timer_delay(js) == -1.0);
    check("no timers: run_due runs nothing",
          pf_js_run_due(js, pf_js_now_ms() + 1e6) == 0);

    /* ordering by due time, then by creation order */
    base = pf_js_now_ms();
    expect_out(js, "setTimeout does not run synchronously",
               "setTimeout(() => console.log('b'), 500);"
               "setTimeout(() => console.log('a'), 5);"
               "setTimeout(() => console.log('c'), 500);"
               "setTimeout(() => console.log('z'), 5000);"
               "console.log('sync')", "sync\n");
    check("4 timers pending", pf_js_timer_count(js) == 4);
    d = pf_js_next_timer_delay(js);
    check("next delay is between 0 and 5 ms",
          d >= 0.0 && d <= 5.0);
    cap_reset();
    check("nothing due in the past", pf_js_run_due(js, base - 1000.0) == 0);
    n = pf_js_run_due(js, base + 2000.0);
    check("three timers ran", n == 3);
    expect_cap("order a, b, c", "a\nb\nc\n");
    d = pf_js_next_timer_delay(js);
    check("next delay for the 5 s timer", d > 2000.0 && d <= 5000.0);
    cap_reset();
    n = pf_js_run_due(js, base + 1e6);
    check("last timer", n == 1 && strcmp(cap, "z\n") == 0 &&
          pf_js_timer_count(js) == 0);

    /* nested timers wait for the next pump; microtasks run right away */
    base = pf_js_now_ms() + 1000.0;
    cap_reset();
    ev(js, "setTimeout(() => { console.log('outer');"
           "  setTimeout(() => console.log('inner'), 0);"
           "  Promise.resolve().then(() => console.log('micro')); }, 0);"
           "setTimeout(() => console.log('second'), 1);", err, sizeof(err));
    n = pf_js_run_due(js, base);
    check("nested: two ran in the first pump", n == 2);
    expect_cap("nested: outer, micro, second", "outer\nmicro\nsecond\n");
    check("nested: inner is pending", pf_js_timer_count(js) == 1);
    cap_reset();
    n = pf_js_run_due(js, base);
    check("nested: inner ran in the second pump",
          n == 1 && strcmp(cap, "inner\n") == 0);

    /* clearTimeout */
    cap_reset();
    ev(js, "var id = setTimeout(() => console.log('no'), 0);"
           "setTimeout(() => console.log('yes'), 0);"
           "clearTimeout(id); clearTimeout(id); clearTimeout(987654);"
           "clearTimeout(); clearTimeout('junk'); clearTimeout({});"
           "var later; setTimeout(() => clearTimeout(later), 0);"
           "later = setTimeout(() => console.log('bad'), 0);"
           "console.log(typeof id, id > 0)", err, sizeof(err));
    n = pf_js_run_due(js, pf_js_now_ms() + 1000.0);
    check("clearTimeout: two callbacks ran", n == 2);
    expect_cap("clearTimeout: cancelled ones never fire",
               "number true\nyes\n");
    check("clearTimeout: queue empty", pf_js_timer_count(js) == 0);

    /* setInterval, extra args, clearInterval from inside the callback */
    cap_reset();
    ev(js, "var cnt = 0; var iv = setInterval(function (tag) {"
           "  cnt++; console.log(tag + cnt);"
           "  if (cnt === 3) clearInterval(iv); }, 10, 't');",
       err, sizeof(err));
    base = pf_js_now_ms() + 1000.0;
    check("interval: first tick", pf_js_run_due(js, base) == 1);
    check("interval: not due again yet", pf_js_run_due(js, base + 5.0) == 0);
    check("interval: second tick", pf_js_run_due(js, base + 10.0) == 1);
    check("interval: third tick", pf_js_run_due(js, base + 20.0) == 1);
    check("interval: cleared itself", pf_js_run_due(js, base + 1e6) == 0 &&
          pf_js_timer_count(js) == 0);
    expect_cap("interval: output", "t1\nt2\nt3\n");

    /* setInterval(fn, 0) is clamped, so one pump runs it only once */
    cap_reset();
    ev(js, "var z = setInterval(() => console.log('tick'), 0);",
       err, sizeof(err));
    base = pf_js_now_ms() + 1000.0;
    n = pf_js_run_due(js, base);
    check("interval 0: one tick per pump", n == 1 &&
          pf_js_run_due(js, base) == 0);
    ev(js, "clearInterval(z)", err, sizeof(err));
    check("interval 0: cleared from script", pf_js_timer_count(js) == 0);

    /* string timers and argument passing */
    cap_reset();
    ev(js, "setTimeout(\"console.log('str')\", 0);"
           "setTimeout((a, b) => console.log(a + b), 0, 1, 2);"
           "setTimeout(() => console.log('nan delay'), 'abc');"
           "setTimeout(() => console.log('neg delay'), -50);",
       err, sizeof(err));
    n = pf_js_run_due(js, pf_js_now_ms() + 1000.0);
    check("string/args: four ran", n == 4);
    expect_cap("string/args: output", "str\n3\nnan delay\nneg delay\n");

    /* an exception in one timer is reported and does not stop the next */
    cap_reset();
    ev(js, "setTimeout(() => { throw new Error('boom'); }, 0);"
           "setTimeout(() => console.log('after'), 0);", err, sizeof(err));
    n = pf_js_run_due(js, pf_js_now_ms() + 1000.0);
    check("timer error: both ran", n == 2);
    check("timer error: reported as Uncaught",
          strncmp(cap, "Uncaught Error: boom", 20) == 0);
    check("timer error: next timer still ran",
          strstr(cap, "\nafter\n") != NULL);

    /* a timer that re-arms itself forever must not trap run_due */
    cap_reset();
    ev(js, "var spins = 0;"
           "function spin() { spins++; setTimeout(spin, 0); } spin();",
       err, sizeof(err));
    base = pf_js_now_ms() + 1000.0;
    n = pf_js_run_due(js, base);
    check("self re-arming timer: one run per pump", n == 1);
    for (n = 0; n < 10; n++) pf_js_run_due(js, base + 100.0 * (n + 1));
    expect_out(js, "self re-arming timer: ran 12 times", "console.log(spins)",
               "12\n");

    ev(js, "setTimeout(function () {}, 60000); setInterval(function () {}, 5)",
       err, sizeof(err));
    pf_js_free(js); /* pending timers are released (ASan checks leaks) */
    check("free with pending timers", 1);
}

static void test_runaway(void) {
    PfJs *js = pf_js_new(0, 200);
    char err[512];
    double t0, dt;
    int rc, n;
    printf("runaway scripts (limit 200 ms)\n");
    if (js == NULL) { check("pf_js_new", 0); return; }
    pf_js_set_console(js, on_console, NULL);

    t0 = pf_js_now_ms();
    rc = ev(js, "var i = 0;\nwhile (1) { i++; }", err, sizeof(err));
    dt = pf_js_now_ms() - t0;
    printf("    while(1){} stopped after %.0f ms: %s\n", dt, err);
    check("while(1){} returns PF_JS_TIMEOUT", rc == PF_JS_TIMEOUT);
    check("while(1){} stopped near the limit", dt >= 150.0 && dt < 3000.0);
    check("timeout message", strstr(err, "exceeded the 200 ms") != NULL);
    check("timeout message says where", strstr(err, "page.js:") != NULL);

    expect_out(js, "engine usable after a timeout",
               "console.log(i > 1000)", "true\n");

    t0 = pf_js_now_ms();
    rc = ev(js, "try { for (;;) {} } catch (e) { console.log('caught'); }"
                " finally { console.log('fin'); }"
                " console.log('survived')", err, sizeof(err));
    dt = pf_js_now_ms() - t0;
    check("script cannot catch the interrupt",
          rc == PF_JS_TIMEOUT && strstr(cap, "caught") == NULL &&
          strstr(cap, "survived") == NULL && dt < 3000.0);

    /* endless recursion through promise jobs: each job is short */
    t0 = pf_js_now_ms();
    cap_reset();
    rc = ev(js, "var jobs = 0;"
                "function again() { jobs++; Promise.resolve().then(again); }"
                " again();", err, sizeof(err));
    dt = pf_js_now_ms() - t0;
    printf("    promise job loop stopped after %.0f ms: %s\n", dt, err);
    check("endless promise jobs are interrupted",
          rc == PF_JS_TIMEOUT && dt >= 150.0 && dt < 3000.0);
    cap_reset();
    rc = ev(js, "console.log('next')", err, sizeof(err));
    printf("    eval after the job loop: rc=%d\n", rc);
    check("leftover job loop keeps timing out, never hangs",
          rc == PF_JS_TIMEOUT && strcmp(cap, "next\n") == 0);
    pf_js_free(js);

    /* runaway inside a timer callback */
    js = pf_js_new(0, 200);
    if (js == NULL) { check("pf_js_new", 0); return; }
    pf_js_set_console(js, on_console, NULL);
    cap_reset();
    ev(js, "setTimeout(() => { while (true) {} }, 0);"
           "setTimeout(() => console.log('late'), 0);", err, sizeof(err));
    t0 = pf_js_now_ms();
    n = pf_js_run_due(js, pf_js_now_ms() + 1000.0);
    dt = pf_js_now_ms() - t0;
    printf("    runaway timer stopped after %.0f ms: %s", dt, cap);
    check("runaway timer is interrupted", n == 1 && dt >= 150.0 &&
          dt < 3000.0 && strstr(cap, "Uncaught Error: script interrupted")
          != NULL);
    check("the other timer is kept for the next pump",
          pf_js_timer_count(js) == 1);
    cap_reset();
    n = pf_js_run_due(js, pf_js_now_ms() + 1000.0);
    check("and runs then", n == 1 && strcmp(cap, "late\n") == 0);

    /* catastrophic regex backtracking must not hang either */
    t0 = pf_js_now_ms();
    rc = ev(js, "/^(a+)+$/.test('aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa!')",
            err, sizeof(err));
    dt = pf_js_now_ms() - t0;
    printf("    pathological regex returned %d after %.0f ms\n", rc, dt);
    check("pathological regex returns within the limit",
          (rc == PF_JS_TIMEOUT || rc == PF_JS_OK) && dt < 3000.0);

    /* long native call: sort with a slow comparator / big join */
    t0 = pf_js_now_ms();
    rc = ev(js, "var big = []; for (var k = 0; k < 1e9; k++) big.push(k);",
            err, sizeof(err));
    dt = pf_js_now_ms() - t0;
    check("huge loop ends by timeout or memory, not a hang",
          rc != PF_JS_OK && dt < 5000.0);
    pf_js_free(js);
}

static void test_memory(void) {
    PfJs *js = pf_js_new(8 * 1024 * 1024, 20000);
    char err[512];
    int rc, i;
    printf("memory limit (8 MB)\n");
    if (js == NULL) { check("pf_js_new", 0); return; }
    pf_js_set_console(js, on_console, NULL);

    expect_out(js, "normal work fits",
               "var arr = []; for (var i = 0; i < 1000; i++) arr.push('s' + i);"
               "console.log(arr.length)", "1000\n");

    /* one oversized request on a healthy heap: error, then business as usual */
    rc = ev(js, "new ArrayBuffer(512 * 1024 * 1024)", err, sizeof(err));
    printf("    512 MB ArrayBuffer: rc=%d %s\n", rc, err);
    check("oversized ArrayBuffer returns PF_JS_NOMEM", rc == PF_JS_NOMEM);
    expect_out(js, "engine usable after a refused big allocation",
               "console.log(new ArrayBuffer(1024).byteLength)", "1024\n");
    rc = ev(js, "try { new ArrayBuffer(512 * 1024 * 1024) } catch (e) {"
                " console.log('script saw', e.message) }", err, sizeof(err));
    check("script can catch a refused allocation", rc == PF_JS_OK &&
          strstr(cap, "script saw out of memory") != NULL);

    rc = ev(js, "var s = 'x'; while (true) s += s;", err, sizeof(err));
    printf("    string doubling: rc=%d %s\n", rc, err);
    check("string doubling is an error, not a crash", rc != PF_JS_OK);
    ev(js, "s = null", err, sizeof(err));

    rc = ev(js, "new Array(4e9)", err, sizeof(err));
    check("sparse giant array handled", rc == PF_JS_OK || rc == PF_JS_ERROR ||
          rc == PF_JS_NOMEM);

    /* fill the heap for good */
    rc = ev(js, "var hog = [];\n"
                "while (true) hog.push(new Array(1000).join('xyz') + hog.length);",
            err, sizeof(err));
    printf("    hog: rc=%d %s\n", rc, err);
    check("allocation loop returns PF_JS_NOMEM", rc == PF_JS_NOMEM);
    check("message says out of memory",
          strncmp(err, "InternalError: out of memory", 28) == 0);

    /* The heap is still full (hog is a global). Whatever runs next either
       works or reports PF_JS_NOMEM; it must not crash or blame the script. */
    for (i = 0; i < 20; i++) {
        rc = ev(js, "var more = []; for (var q = 0; q < 2000; q++)"
                    " more.push({ q: q, s: 'v' + q });", err, sizeof(err));
        if (rc != PF_JS_OK && rc != PF_JS_NOMEM) break;
    }
    if (i < 20) printf("    full heap: rc=%d %s\n", rc, err);
    check("full heap: later scripts give OK or PF_JS_NOMEM only", i == 20);
    pf_js_free(js);
    check("free a full heap", 1);

    /* out of memory while a script floods the timer queue */
    js = pf_js_new(8 * 1024 * 1024, 20000);
    if (js == NULL) { check("pf_js_new", 0); return; }
    rc = ev(js, "var keep = []; while (true) { keep.push(setTimeout(function () {},"
                " 1e6)); }", err, sizeof(err));
    printf("    timer flood: rc=%d, %d timers queued\n", rc,
           pf_js_timer_count(js));
    check("timer flood is stopped by the memory limit",
          rc == PF_JS_NOMEM && pf_js_timer_count(js) > 0);
    rc = pf_js_run_due(js, pf_js_now_ms() + 2e6);
    check("pumping a flooded queue returns", rc >= 0);
    pf_js_free(js);
    check("free after timer flood", 1);

    /* limits too small to do anything must not crash, at any size */
    for (i = 0; i < 40; i++) {
        js = pf_js_new((size_t)(i + 1) * 16 * 1024, 2000);
        if (js != NULL) {
            rc = ev(js, "var t = []; for (;;) t.push([1,2,3,4,5,6,7,8]);",
                    err, sizeof(err));
            if (rc != PF_JS_NOMEM) {
                printf("    limit %d KB: rc=%d %s\n", (i + 1) * 16, rc, err);
                break;
            }
            pf_js_free(js);
        }
    }
    check("tiny limits (16 KB .. 640 KB): PF_JS_NOMEM, no crash", i == 40);
    if (i < 40) pf_js_free(js);
}

static void test_endian(void) {
    PfJs *js = pf_js_new(0, 0);
    int be = host_is_big_endian();
    printf("endianness (host is %s-endian, %d-bit pointers)\n",
           be ? "BIG" : "little", (int)(sizeof(void *) * 8));
    if (js == NULL) { check("pf_js_new", 0); return; }
    pf_js_set_console(js, on_console, NULL);

    expect_out(js, "hex helper",
               "function hex(buf) { return Array.from(new Uint8Array(buf),"
               " b => (b < 16 ? '0' : '') + b.toString(16)).join(''); }"
               "console.log(hex(new Uint8Array([0, 15, 255]).buffer))",
               "000fff\n");

    /* DataView: explicit byte order must be the same on every host */
    expect_out(js, "DataView setUint32 BE/LE",
               "var dv = new DataView(new ArrayBuffer(8));"
               "dv.setUint32(0, 0x01020304); dv.setUint32(4, 0x01020304, true);"
               "console.log(hex(dv.buffer))", "0102030404030201\n");
    expect_out(js, "DataView getUint32 BE/LE",
               "console.log(dv.getUint32(0).toString(16),"
               " dv.getUint32(0, true).toString(16),"
               " dv.getUint32(4, true).toString(16),"
               " dv.getUint16(1).toString(16), dv.getUint16(1, true).toString(16))",
               "1020304 4030201 1020304 203 302\n");
    expect_out(js, "DataView int8/int16/int32 sign",
               "dv.setInt16(0, -2); dv.setInt32(2, -3, true); dv.setInt8(6, -4);"
               "console.log(hex(dv.buffer), dv.getInt16(0), dv.getInt32(2, true),"
               " dv.getInt8(6), dv.getUint16(0), dv.getInt16(0, true))",
               "fffefdfffffffc01 -2 -3 -4 65534 -257\n");
    expect_out(js, "DataView Float64 BE/LE bytes",
               "var f = new DataView(new ArrayBuffer(16));"
               "f.setFloat64(0, 1.5); f.setFloat64(8, 1.5, true);"
               "console.log(hex(f.buffer))",
               "3ff8000000000000000000000000f83f\n");
    expect_out(js, "DataView Float64 round trips",
               "var vals = [0, -0, 1.5, -2.25, Math.PI, 1e308, 5e-324,"
               " 1.7976931348623157e308, 123456789.123456789, Infinity, -Infinity];"
               "var okc = 0;"
               "for (var v of vals) for (var le of [false, true]) {"
               "  f.setFloat64(0, v, le);"
               "  if (Object.is(f.getFloat64(0, le), v)) okc++; }"
               "f.setFloat64(0, NaN); console.log(okc, isNaN(f.getFloat64(0)))",
               "22 true\n");
    expect_out(js, "DataView Float64 from known bytes",
               "var k = new DataView(new Uint8Array("
               "[0x40, 0x09, 0x21, 0xfb, 0x54, 0x44, 0x2d, 0x18]).buffer);"
               "console.log(k.getFloat64(0) === Math.PI,"
               " k.getFloat64(0, true) === Math.PI)",
               "true false\n");
    expect_out(js, "DataView Float32 BE/LE",
               "var g = new DataView(new ArrayBuffer(8));"
               "g.setFloat32(0, -0.15625); g.setFloat32(4, -0.15625, true);"
               "console.log(hex(g.buffer), g.getFloat32(0), g.getFloat32(4, true))",
               "be200000000020be -0.15625 -0.15625\n");
    expect_out(js, "DataView BigInt64 BE/LE",
               "var h = new DataView(new ArrayBuffer(16));"
               "h.setBigUint64(0, 0x0102030405060708n);"
               "h.setBigInt64(8, -2n, true);"
               "console.log(hex(h.buffer), h.getBigUint64(0).toString(16),"
               " h.getBigUint64(0, true).toString(16), h.getBigInt64(8, true))",
               "0102030405060708feffffffffffffff 102030405060708"
               " 807060504030201 -2\n");

    /* typed arrays use the HOST byte order, like every browser */
    expect_out(js, "Uint32Array is host-endian",
               "console.log(hex(new Uint32Array([0x01020304]).buffer))",
               be ? "01020304\n" : "04030201\n");
    expect_out(js, "Uint16Array / Int16Array are host-endian",
               "console.log(hex(new Uint16Array([0x0102, 0xfffe]).buffer),"
               " new Int16Array(new Uint8Array([0xff, 0xfe]).buffer)[0])",
               be ? "0102fffe -2\n" : "0201feff -257\n");
    expect_out(js, "Float64Array is host-endian",
               "console.log(hex(new Float64Array([1.5]).buffer))",
               be ? "3ff8000000000000\n" : "000000000000f83f\n");
    expect_out(js, "Float32Array is host-endian",
               "console.log(hex(new Float32Array([-0.15625]).buffer))",
               be ? "be200000\n" : "000020be\n");
    expect_out(js, "BigUint64Array is host-endian",
               "console.log(hex(new BigUint64Array([0x0102030405060708n]).buffer))",
               be ? "0102030405060708\n" : "0807060504030201\n");
    expect_out(js, "typed array and DataView agree on host order",
               "var u = new Uint32Array([0xdeadbeef]);"
               "var w = new DataView(u.buffer);"
               "var hostLE = new Uint8Array(new Uint16Array([1]).buffer)[0] === 1;"
               "console.log(w.getUint32(0, hostLE) === 0xdeadbeef, hostLE)",
               be ? "true false\n" : "true true\n");
    expect_out(js, "Float64Array round trips",
               "var fa = new Float64Array(vals); var ok2 = 0;"
               "for (var i2 = 0; i2 < vals.length; i2++)"
               "  if (Object.is(fa[i2], vals[i2])) ok2++;"
               "var cp = new Float64Array(fa.buffer.slice(0));"
               "console.log(ok2, cp[4] === Math.PI, Object.is(cp[1], -0))",
               "11 true true\n");
    expect_out(js, "Float32Array rounding and Uint8ClampedArray",
               "console.log(new Float32Array([0.1])[0] === Math.fround(0.1),"
               " new Float32Array([0.1])[0], new Uint8ClampedArray([300, -5, 1.5])"
               ".join(), new Int8Array([200])[0], new Uint8Array([257])[0])",
               "true 0.10000000149011612 255,0,2 -56 1\n");
    expect_out(js, "typed array set/subarray/sort",
               "var ta = new Int32Array([5, -1, 3]); ta.sort();"
               "var sub = ta.subarray(1); sub[0] = 77;"
               "console.log(ta.join(), sub.length, ta.byteLength)",
               "-1,77,5 2 12\n");

    /* numbers: NaN-boxing, int/double transitions, dtoa, parsing */
    expect_out(js, "integer edges",
               "console.log(2147483647 + 1, -2147483648 - 1, 1 << 31, -1 >>> 0,"
               " 0x7fffffff | 0, 4294967296 | 0, Math.imul(0xffffffff, 5),"
               " 9007199254740991 + 2, 5 / 2, -7 % 3, 7 >> 1, ~5)",
               "2147483648 -2147483649 -2147483648 4294967295 2147483647 0 -5"
               " 9007199254740992 2.5 -1 3 -6\n");
    expect_out(js, "special values",
               "console.log(0 / 0, 1 / 0, -1 / 0, Object.is(-0, 0 * -1),"
               " 1 / -0, typeof NaN, NaN === NaN, [NaN].includes(NaN),"
               " Number.MAX_VALUE, Number.MIN_VALUE, Number.EPSILON)",
               "NaN Infinity -Infinity true -Infinity number false true"
               " 1.7976931348623157e+308 5e-324 2.220446049250313e-16\n");
    expect_out(js, "number to string",
               "console.log(0.1 + 0.2, 1e21, 1e-7, 123456789012345680000,"
               " (255).toString(16), (0.5).toString(2), (1234.5678).toFixed(2),"
               " (0.000001234).toExponential(2), (1e21).toFixed(2),"
               " (123.456).toPrecision(4), 1 / 3, 100, -1.5e-10)",
               "0.30000000000000004 1e+21 1e-7 123456789012345680000 ff 0.1"
               " 1234.57 1.23e-6 1e+21 123.5 0.3333333333333333 100 -1.5e-10\n");
    expect_out(js, "string to number",
               "console.log(parseFloat('3.14159'), Number('0x1F'), +'1e3',"
               " parseInt('777', 8), Number('  12  '), Number('1.7976931348623157e308'),"
               " Number('4.9e-324'), parseInt('9007199254740993'), +'-0.0000001')",
               "3.14159 31 1000 511 12 1.7976931348623157e+308 5e-324"
               " 9007199254740992 -1e-7\n");
    expect_out(js, "Math",
               "console.log(Math.sqrt(2), Math.pow(2, 0.5) === Math.SQRT2,"
               " Math.floor(-1.5), Math.round(2.5), Math.round(-2.5),"
               " Math.trunc(-4.7), Math.hypot(3, 4), Math.clz32(1),"
               " Math.max(1, 2, 3), Math.sign(-3), Math.abs(Math.cbrt(27) - 3) < 1e-14,"
               " Math.log2(8), Math.atan2(1, 1) * 4 === Math.PI, Math.exp(1) === Math.E)",
               "1.4142135623730951 true -2 3 -2 -4 5 31 3 -1 true 3 true true\n");
    expect_out(js, "Date (UTC)",
               "console.log(new Date(0).toISOString(),"
               " Date.UTC(2026, 11, 5, 12, 30, 15),"
               " new Date(1796473815000).toISOString(),"
               " Date.parse('2001-03-24T00:00:00Z'), typeof Date.now())",
               "1970-01-01T00:00:00.000Z 1796473815000 2026-12-05T12:30:15.000Z"
               " 985392000000 number\n");

    /* strings: 8-bit and 16-bit storage, hashing, UTF-8 out */
    expect_out(js, "string hash: same text built different ways is one key",
               "var o = {}; o['abc'] = 1; var kk = ['a', 'b'].join('') + 'c';"
               "var wide = String.fromCharCode(0x4e16, 0x754c);"
               "o[wide] = 2; var w2 = '\\u4e16' + '\\u754c';"
               "var m2 = new Map([['abc', 'm1'], [wide, 'm2']]);"
               "console.log(o[kk], o[w2], m2.get(kk), m2.get(w2),"
               " ('ab' + 'c') === 'abc', Object.keys(o).length)",
               "1 2 m1 m2 true 2\n");
    expect_out(js, "string hash: 5000 keys all found, order kept",
               "var big = {}; var bm = new Map(); var miss = 0;"
               "for (var n = 0; n < 5000; n++) {"
               "  big['key_' + n] = n; bm.set('\\u00e9' + n + '\\u4e16', n); }"
               "for (n = 0; n < 5000; n++) {"
               "  if (big['key_' + n] !== n) miss++;"
               "  if (bm.get('\\u00e9' + n + '\\u4e16') !== n) miss++; }"
               "var ks = Object.keys(big);"
               "console.log(miss, ks.length, ks[0], ks[4999], 'key_77' in big,"
               " 'key_5000' in big)",
               "0 5000 key_0 key_4999 true false\n");
    expect_out(js, "FNV-1a over UTF-16 units matches the C value",
               "function fnv(s) { var h = 0x811c9dc5;"
               "  for (var i = 0; i < s.length; i++) {"
               "    h ^= s.charCodeAt(i); h = Math.imul(h, 0x01000193); }"
               "  return (h >>> 0).toString(16); }"
               "console.log(fnv('PocketFox'), fnv('h\\u00e9llo \\u4e16\\u754c'),"
               " fnv('\\ud83d\\ude00'))",
               "bb3e9664 51549d97 cb31c4b8\n");
    expect_out(js, "UTF-16 internals",
               "var e = '\\ud83d\\ude00';"
               "console.log(e.length, e.codePointAt(0).toString(16),"
               " e.charCodeAt(1).toString(16), [...e].length,"
               " String.fromCodePoint(0x1F600) === e, 'A\\u030a'.normalize('NFC')"
               " === '\\u00c5', '\\u00e9'.toUpperCase() === '\\u00c9',"
               " 'stra\\u00dfe'.toUpperCase(), encodeURIComponent('\\u00e9\\u4e16' + e),"
               " decodeURIComponent('%E4%B8%96') === '\\u4e16')",
               "2 1f600 de00 1 true true true STRASSE %C3%A9%E4%B8%96%F0%9F%98%80"
               " true\n");
    expect_out(js, "console output is UTF-8",
               "console.log('\\u00e9\\u4e16' + e)",
               "\xc3\xa9\xe4\xb8\x96\xf0\x9f\x98\x80\n");
    expect_out(js, "UTF-8 source text",
               "console.log('\xc3\xa9\xe4\xb8\x96'.length,"
               " '\xc3\xa9'.charCodeAt(0), '\xf0\x9f\x98\x80' === e)",
               "2 233 true\n");
    expect_out(js, "string compare and localeCompare-free sort",
               "console.log(['b', 'a', '\\u00e9', 'B', 'aa', '\\u4e16'].sort().join(),"
               " 'abc' < 'abd', '\\u00e9' > 'z', 'a'.repeat(3) + 'b'.slice(-1))",
               "B,a,aa,b,\xc3\xa9,\xe4\xb8\x96 true true aaab\n");
    expect_out(js, "JSON keeps numbers and unicode exact",
               "var js2 = JSON.stringify({ n: [0.1, 1e21, -0, 5e-324, 4294967295],"
               " s: '\\u00e9\\u2028' + e });"
               "console.log(js2, JSON.parse(js2).s.length)",
               "{\"n\":[0.1,1e+21,0,5e-324,4294967295],"
               "\"s\":\"\xc3\xa9\xe2\x80\xa8\xf0\x9f\x98\x80\"} 4\n");
    pf_js_free(js);
}

int main(void) {
    printf("pocketfox_js tests\n");
    test_basics();
    test_es2015();
    test_errors();
    test_timers();
    test_runaway();
    test_memory();
    test_endian();
    printf("\n%d passed, %d failed\n%s\n", passes, fails,
           fails ? "SOME TESTS FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
