/* SPDX-License-Identifier: MIT
 *
 * pocketfox_jsdom.h - JavaScript <-> DOM bindings for PocketFox
 *
 * One PfJsPage connects one parsed document (pocketfox_dom.h) to one script
 * engine (pocketfox_js.h): it runs the page's <script>s, gives them the usual
 * browser objects (window, document, elements, events, timers,
 * XMLHttpRequest, fetch, localStorage, ...) and tells the host when the
 * document has changed so it can be drawn again.
 *
 * The rest of the browser includes ONLY this header (plus pocketfox_dom.h
 * for the PfDoc / PfNode types). No engine headers are needed.
 *
 * Thread model
 * ------------
 * A page, its PfDoc and every call below belong to ONE thread at a time.
 * There is no locking. It is fine to create the page and run its scripts on
 * a loader thread and then hand both to the main thread, as long as the two
 * never touch it at the same moment. Nothing here blocks or sleeps: the
 * host drives the page by calling pf_jsdom_pump() (see below). The only
 * calls that can take long are the host's own callbacks (fetch_script,
 * alert, ...).
 *
 * Inside a host callback the page is busy: the only pf_jsdom_* call allowed
 * there is pf_jsdom_net_done(). Never call pf_jsdom_free() from a callback;
 * note the request (for example in navigate) and act on it after the
 * current pf_jsdom_* call has returned.
 *
 * Lifetime
 * --------
 * The PfDoc must outlive the page. Close a page in this order:
 *     pf_jsdom_free(page);     first: frees the engine and every wrapper
 *     pf_dom_free(doc);        then the document
 * pf_jsdom_free() may be called at any time between calls: with timers
 * pending, with network requests in flight (the host gets net_cancel for
 * each) or with scripts never run.
 *
 * Nodes and the host
 * ------------------
 * Scripts change the tree. After any call that runs script (run_scripts,
 * pump, click, submit, dispatch, eval) a PfNode pointer the host kept may
 * have been removed from the document - but it is still valid memory:
 * removed nodes are only ever freed by pf_jsdom_reclaim(), which the host
 * calls when it holds no pointers to detached nodes (the natural place is
 * right after it has rebuilt its layout from the document). If the host
 * never calls it, nothing is freed before pf_dom_free().
 *
 * The host may change the document itself between calls (pocketfox_dom.h);
 * that is memory-safe, and scripts see the new tree at once. Nodes the host
 * removed are given back by the next pf_jsdom_reclaim(), like nodes that
 * scripts removed. Do not change the tree from inside a callback.
 *
 * C89-clean: this header and pocketfox_jsdom.c compile with
 *   -std=c89 -pedantic (engine headers taken as system headers).
 */
#ifndef POCKETFOX_JSDOM_H
#define POCKETFOX_JSDOM_H

#include <stddef.h>
#include "pocketfox_dom.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PfJsPage PfJsPage;

/* One network request made by XMLHttpRequest or fetch(). All strings are
 * NUL-terminated UTF-8 and only valid during the net_request callback. */
typedef struct PfJsdomRequest {
    const char *method;    /* "GET", "POST", ... (upper case)               */
    const char *url;       /* absolute and canonical: see "Request URLs"     */
    const char *headers;   /* "Name: value\r\n" lines set by the script, or "" */
    const char *body;      /* request body, or NULL                          */
    size_t      body_len;
    const char *origin;    /* origin of the page, e.g. "http://example.com";
                              "null" for a page without one (file:, about:) */
    int         same_origin; /* 1 if url has the page's origin               */
} PfJsdomRequest;

/*
 * Request URLs
 * ------------
 * Which host a request goes to, and whether that is the page's own origin,
 * is decided in C (not by script code) on a URL that has been checked and
 * rewritten into one canonical form; that same string is what net_request
 * and fetch_script receive, so the check and the transfer cannot disagree:
 *
 *     http://host[:port]/path[?query]      https://host[:port]/path[?query]
 *
 * scheme and host lower case, default port (80 / 443) dropped, no fragment,
 * and in the path and query every space, control character, backslash,
 * non-ASCII byte and "<>` percent-encoded. A URL is refused - the script
 * gets a network error and the host is never called - if its authority has
 * user info ('@'), a backslash, whitespace, a control or non-ASCII
 * character or '%', if the host is empty, or if the port is not 1..65535.
 * (So internationalized host names must already be in punycode.)
 *
 * file: URLs ("file:///path") are refused unless the page itself is a file:
 * page AND the host set PF_JSDOM_ALLOW_FILE_ACCESS; then same_origin is 0
 * and the host decides which paths are acceptable. A file: page may always
 * load its <script src> from file: URLs (as script, not as data); an http
 * page never can. Every other scheme (data:, ftp:, blob:, ...) is refused.
 *
 * A page whose own URL is not http(s) has an opaque origin: nothing is
 * same-origin with it, and its localStorage lives in memory only
 * (storage_load / storage_save are not called for it).
 */

/* Storage kinds for storage_load / storage_save. */
#define PF_JSDOM_STORAGE_LOCAL    0
#define PF_JSDOM_STORAGE_SESSION  1

/*
 * What the host provides. Every callback is optional (NULL = feature off or
 * a harmless default); 'ctx' is passed back as the first argument.
 * "Borrowed" strings returned by the host are copied before the callback's
 * caller does anything else, so a static or reused buffer is fine.
 */
typedef struct PfJsdomHost {
    void *ctx;

    /* console.log & co. and uncaught script errors (levels: PF_JS_CONSOLE_*
     * in pocketfox_js.h). */
    void (*console)(void *ctx, int level, const char *msg, size_t len);

    /* Fetch one external <script src>. Synchronous. Return 0 and set *data
     * / *len (the bytes are taken as UTF-8), or non-zero on failure.
     * 'release' is then called once for the same data pointer. */
    int  (*fetch_script)(void *ctx, const char *url, char **data, size_t *len);
    void (*release)(void *ctx, char *data);

    /* Start an XMLHttpRequest / fetch() request. Must not block: remember
     * 'id', do the transfer however the host likes and report the result
     * with pf_jsdom_net_done() - later, or right away from inside this
     * callback. By default only same-origin requests get this far (see
     * PF_JSDOM_ALLOW_CROSS_ORIGIN). net_cancel: the script aborted the
     * request or the page is being freed; do not report it afterwards
     * (a late pf_jsdom_net_done() for a cancelled id is ignored while the
     * page lives). */
    void (*net_request)(void *ctx, int id, const PfJsdomRequest *req);
    void (*net_cancel)(void *ctx, int id);

    /* location.href = ..., location.assign/replace/reload, a script calling
     * click() on a link: the script wants the browser to go to 'url'
     * (absolute). replace is 1 for location.replace(). history_go:
     * history.back() is delta -1, forward() +1, go(n) n. */
    void (*navigate)(void *ctx, const char *url, int replace);
    void (*history_go)(void *ctx, int delta);

    /* A script submitted a form: form.submit(), form.requestSubmit(), or
     * click() on a submit button whose submit event was not cancelled.
     * submitter is the button, or NULL. (A user click reported with
     * pf_jsdom_click() does NOT come here: its return value tells the host
     * to go on with the submit itself.) */
    void (*submit)(void *ctx, PfNode *form, PfNode *submitter);

    /* document.cookie. cookie_get returns the "a=1; b=2" string for the
     * page URL (borrowed; NULL = none). cookie_set gets what the script
     * assigned, e.g. "a=1; path=/; max-age=60". */
    const char *(*cookie_get)(void *ctx, const char *url);
    void (*cookie_set)(void *ctx, const char *url, const char *cookie);

    /* localStorage / sessionStorage persistence. The page keeps both in
     * memory; storage_load is asked once per kind, the first time a script
     * touches it, and returns the string last given to storage_save for
     * this origin (borrowed; NULL = empty). storage_save is called after a
     * script changed the storage (once per script run, not per setItem).
     * The data is a JSON object of strings; treat it as opaque. Scripts may
     * add data up to 5,000,000 UTF-16 code units of keys plus values per
     * storage (as counted by JavaScript's String.length, so at most about
     * 15 MB of UTF-8 in 'data'). 'origin' is the canonical origin computed
     * in C. */
    const char *(*storage_load)(void *ctx, const char *origin, int kind);
    void (*storage_save)(void *ctx, const char *origin, int kind,
                         const char *data, size_t len);

    /* alert / confirm / prompt. They may block on the user (the script's
     * time budget is paused meanwhile) or answer at once. confirm returns
     * 1 for OK. prompt returns the text (borrowed) or NULL for Cancel.
     * Without a callback: alert does nothing, confirm is false, prompt is
     * null. */
    void (*alert)(void *ctx, const char *msg);
    int  (*confirm)(void *ctx, const char *msg);
    const char *(*prompt)(void *ctx, const char *msg, const char *def);

    /* "The document changed, draw it again." Called at most once per
     * pf_jsdom_* call, at its end, however many changes the scripts made.
     * pf_jsdom_* calls are allowed from here. */
    void (*changed)(void *ctx);
} PfJsdomHost;

/* flags */
#define PF_JSDOM_ALLOW_CROSS_ORIGIN 0x1u /* pass cross-origin XHR/fetch to
                                            net_request too (same_origin 0);
                                            the host then decides */
#define PF_JSDOM_ALLOW_FILE_ACCESS  0x2u /* let a file: page request file:
                                            URLs with XHR/fetch (off by
                                            default: any local page could
                                            otherwise read any local file) */

typedef struct PfJsdomConfig {
    size_t   mem_limit;    /* JS heap cap in bytes; 0 = 32 MB                */
    unsigned max_ms;       /* time budget for one script, one timer callback
                              or one event dispatch; 0 = 5000                */
    size_t   stack_limit;  /* C stack scripts may use; 0 = PF_JS_DEFAULT_STACK
                              (fits a 512 KB thread). Use about 4 MB on the
                              main thread.                                   */
    const char *user_agent;/* navigator.userAgent; NULL = "PocketFox"        */
    int viewport_w;        /* window.innerWidth/innerHeight; 0 = 1024 x 768  */
    int viewport_h;
    unsigned flags;
    PfJsdomHost host;
} PfJsdomConfig;

/*
 * Attach scripting to a parsed document. base_url is the page's own URL
 * (location.href; relative URLs are resolved against it, or against
 * <base href> when the page has one). cfg may be NULL (all defaults, no
 * host). The config is copied. No script runs yet. Returns NULL when out of
 * memory.
 *
 * Parse the document with PF_DOM_PARSE_SCRIPTING so <noscript> stays inert.
 *
 * The first page of a process compiles the built-in support script and
 * keeps the result for later pages (a few hundred KB, never freed). Because
 * of that cache, do not call pf_jsdom_new() from two threads at the same
 * moment; everything else only needs "one page, one thread at a time".
 */
PfJsPage *pf_jsdom_new(PfDoc *doc, const char *base_url,
                       const PfJsdomConfig *cfg);
void pf_jsdom_free(PfJsPage *page);

/*
 * Run the page's scripts, once, after pf_jsdom_new():
 *   1. every classic <script> in document order (inline, or external through
 *      fetch_script); document.readyState is "loading",
 *   2. <script defer> in order,
 *   3. readyState "interactive", DOMContentLoaded,
 *   4. <script async> and scripts that scripts added,
 *   5. readyState "complete", the window load event.
 * A script that throws, runs out of time or cannot be fetched is reported
 * to the console and does not stop the others. type="module" and non-script
 * types (JSON, templates) are skipped. Returns the number of scripts run.
 */
int pf_jsdom_run_scripts(PfJsPage *page);

/*
 * Do the work that has become due: network results reported with
 * pf_jsdom_net_done(), timers, scripts added by scripts. Returns the number
 * of things done. Call it when pf_jsdom_next_delay() says so:
 *   -1.0  nothing pending - no need to call until something else happens
 *    0.0  work is ready now
 *    > 0  milliseconds until the next timer
 * (on Mac OS X: one NSTimer re-armed with this value after every pf_jsdom_*
 * call, plus a pump right after each pf_jsdom_net_done()).
 */
int    pf_jsdom_pump(PfJsPage *page);
double pf_jsdom_next_delay(PfJsPage *page);

/*
 * The user clicked 'node'. Dispatches a click event (and, for a submit
 * button, the form's submit event). Returns 1 if the browser should go on
 * with its default action (follow the link, submit the form), 0 if a script
 * cancelled it (preventDefault / return false) or the link was a
 * javascript: URL, which has then been run. A checkbox or radio button is
 * toggled here, in the DOM ("checked" attribute), with input and change
 * events - the host should redraw it from the DOM, not toggle it again.
 */
int pf_jsdom_click(PfJsPage *page, PfNode *node);

/* The user submitted 'form' without a button (Return key). Dispatches
 * submit; 1 = go on, 0 = cancelled. */
int pf_jsdom_submit(PfJsPage *page, PfNode *form);

/* Dispatch a plain event of the given type ("change", "input", "focus",
 * "keydown", ...). target NULL means window. Returns 1 unless a script
 * called preventDefault(). */
#define PF_JSDOM_EV_BUBBLES     0x1u
#define PF_JSDOM_EV_CANCELABLE  0x2u
int pf_jsdom_dispatch(PfJsPage *page, PfNode *target, const char *type,
                      unsigned flags);

/*
 * Report the result of net_request 'id'. On success: status is the HTTP
 * status, headers the response header lines ("Name: value\r\n", may be
 * NULL), body/len the response body (copied). On failure: error is a short
 * message (non-NULL) and the rest is ignored. The script sees the result at
 * the next pf_jsdom_pump(). Same thread as the page. A body longer than
 * 256 MB is turned into a failed request.
 */
void pf_jsdom_net_done(PfJsPage *page, int id, int status,
                       const char *headers, const char *body, size_t len,
                       const char *error);

/* Run script text in the page (bookmarklets, tests). Same return codes and
 * 'err' text as pf_js_eval(); more than 256 MB of text is PF_JS_ERROR. */
int pf_jsdom_eval(PfJsPage *page, const char *src, size_t len,
                  const char *filename, char *err, size_t errsz);

/* 1 if scripts changed the document since the last call (then cleared).
 * For hosts that poll instead of using the 'changed' callback. */
int pf_jsdom_take_dirty(PfJsPage *page);

/* Free nodes that scripts (or the host) removed from the document and that
 * no script can reach any more. Call only while holding no PfNode pointers
 * to detached nodes. Returns the number of subtrees freed. Its cost grows
 * with the number of nodes scripts have touched, so call it per redraw, not
 * per event. */
size_t pf_jsdom_reclaim(PfJsPage *page);

/* Number of uncaught script errors so far (diagnostics). */
unsigned long pf_jsdom_error_count(PfJsPage *page);

/* Requests handed to net_request and not yet delivered or cancelled. */
int pf_jsdom_net_pending(PfJsPage *page);

#ifdef __cplusplus
}
#endif

#endif /* POCKETFOX_JSDOM_H */
