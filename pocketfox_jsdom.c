/* SPDX-License-Identifier: MIT
 *
 * pocketfox_jsdom.c - JavaScript <-> DOM bindings for PocketFox
 *
 * This is the binding layer: together with pocketfox_js.c it is the only
 * code that includes engine headers (QuickJS). It talks to the document
 * only through pocketfox_dom.h.
 *
 * How it is split
 * ---------------
 *   C (this file)      node wrappers and their lifetime, the tree / attribute
 *                      / selector primitives, script loading and ordering,
 *                      the network queue, every host callback.
 *   JS (the prelude,   everything that is plain glue on top of those
 *   pocketfox_jsdom_   primitives: prototypes (Node, Element, ...), events,
 *   prelude.js)        style / classList / dataset, location, storage,
 *                      XMLHttpRequest, fetch. It is compiled once per page
 *                      and gets the primitives as an object ("N") that page
 *                      scripts cannot reach.
 *
 * Wrapper lifetime (the part to read before changing anything)
 * ------------------------------------------------------------
 * A node has at most one wrapper object; the node's user slot points at its
 * PfWrap. A wrapper must live as long as a script can reach its node, or
 * things a script put on it (el.onclick, listeners, el.myData) would vanish.
 * A script can reach a node from any other node of the same tree, so:
 *
 *   - a wrapped node's parent is always wrapped too,
 *   - parent and child wrappers hold a reference to each other.
 *
 * A tree's wrappers are therefore one reference cycle: they stay alive
 * together while anything refers to one of them (the document's tree is
 * held by the page itself) and the engine's cycle collector frees them
 * together when nothing does. The links are kept in step with the DOM by
 * the tree natives below (pf_relink / pf_sync_kids). The finalizer clears
 * the user slot.
 *
 * A removed node whose wrappers are gone cannot be reached by any script.
 * It is put on the "doomed" list (user slot = &page->doom_mark) and freed
 * by pf_jsdom_reclaim(), which first checks again that it really is
 * unreachable. Wrapping a doomed node takes it off the list.
 *
 * Own code is C89 (-std=c89 -pedantic, engine headers via -isystem).
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#if defined(__GNUC__) && defined(__STRICT_ANSI__) && \
    !(defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L)
#define inline __inline__
#endif
#include "quickjs.h"

#include "pocketfox_js.h"
#include "pocketfox_dom.h"
#include "pocketfox_jsdom.h"
#include "pocketfox_jsdom_prelude.h"

#define PF_DEFAULT_MEM      (32u * 1024u * 1024u)
#define PF_DEFAULT_MS       5000u
#define PF_MAX_SCRIPTS      5000   /* per page load; stops document.write loops */

/* Largest script, response body or other host-supplied block accepted.
 * Also keeps every "len + 1" below far away from wrapping. */
#define PF_MAX_BLOB         ((size_t)256 * 1024 * 1024)

#define PF_W_STARTED        0x1u   /* <script>: already run, queued or skipped */
#define PF_W_SCRIPTABLE     0x2u   /* <script> made by createElement(): runs
                                      when it gets connected. Scripts that
                                      came from innerHTML never do. */

/* what kind of URL / origin (pf_url_canon) */
#define PF_URL_BAD          (-1)   /* malformed: refuse */
#define PF_URL_OTHER        0      /* some other scheme; opaque origin */
#define PF_URL_HTTP         1      /* http or https: origin is a tuple */
#define PF_URL_FILE         2      /* file: opaque origin */

typedef struct PfWrap {
    PfNode *node;
    JSValue obj;                   /* the wrapper object itself; NOT a counted
                                      reference */
    struct PfWrap *parent;         /* wrapper of the DOM parent (linked)       */
    struct PfWrap *first_kid;      /* wrapped children, any order              */
    struct PfWrap *next;
    struct PfWrap *prev;
    struct PfWrap *all_next;       /* every wrapper of the page */
    struct PfWrap *all_prev;
    unsigned flags;
} PfWrap;

typedef struct PfNetReq {
    struct PfNetReq *next;
    int id;
    int done;
    int binary;
    unsigned long seq;             /* completion order */
    int status;
    char *headers;
    char *body;
    size_t body_len;
    char *error;
} PfNetReq;

typedef struct PfVec {
    JSValue *v;
    int n;
    int cap;
} PfVec;

enum {
    PF_PROTO_ELEMENT, PF_PROTO_TEXT, PF_PROTO_COMMENT, PF_PROTO_DOCUMENT,
    PF_PROTO_FRAGMENT, PF_PROTO_DOCTYPE, PF_PROTO_LIST, PF_PROTO_COUNT
};

enum {
    PF_H_CLICK, PF_H_SUBMIT, PF_H_EVENT, PF_H_NET, PF_H_READY,
    PF_H_SCRIPT_ERROR, PF_H_FLUSH_WRITE, PF_H_RESOLVE, PF_H_PUSH_WRITE,
    PF_H_COUNT
};

static const char *const pf_hook_names[PF_H_COUNT] = {
    "click", "submit", "event", "net", "ready", "scriptError", "flushWrite",
    "resolve", "pushWrite"
};

struct PfJsPage {
    PfDoc *doc;
    PfJs *js;
    JSContext *ctx;
    PfJsdomConfig cfg;
    char *base_url;
    char *user_agent;
    char *origin;                  /* "http://host[:port]", or "null" */
    int page_kind;                 /* PF_URL_* of base_url */

    PfWrap *all;                   /* every live wrapper */
    int scriptable;                /* wrappers SCRIPTABLE and not STARTED */

    JSValue protos[PF_PROTO_COUNT];
    JSValue hooks[PF_H_COUNT];
    JSValue doc_obj;
    JSValue current_script;

    PfVec pending;                 /* external scripts added by scripts */

    PfNetReq *net;
    int next_net_id;
    unsigned long net_seq;

    PfNode **doomed;
    size_t doomed_n;
    size_t doomed_cap;
    char doom_mark;                /* its address marks a doomed node's slot */

    int closing;
    int in_call;                   /* inside a public entry point */
    int dirty;                     /* for pf_jsdom_take_dirty() */
    int notify;                    /* 'changed' callback owed */
    int parser_inserting;
    int scripts_started;
    int scripts_run;
    int inline_n;
    int ran;                       /* pf_jsdom_run_scripts() was called */
    unsigned long errors;
};

static JSClassID pf_node_class;

/*
 * The prelude compiled to engine bytecode, made by the first page and
 * reused by every later one in this process (parsing the source again for
 * each page costs far more than the rest of pf_jsdom_new() together).
 * Never freed. Not locked: see the note on pf_jsdom_new() in the header.
 */
static unsigned char *pf_prelude_code;
static size_t pf_prelude_code_len;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */

static PfJsPage *pf_page(JSContext *ctx)
{
    return (PfJsPage *)pf_js_host((PfJs *)JS_GetContextOpaque(ctx));
}

static char *pf_strdup(const char *s)
{
    size_t n;
    char *p;
    if (s == NULL)
        return NULL;
    n = strlen(s) + 1;
    p = (char *)malloc(n);
    if (p != NULL)
        memcpy(p, s, n);
    return p;
}

static char *pf_memdup0(const char *s, size_t n)
{
    char *p = (n <= PF_MAX_BLOB) ? (char *)malloc(n + 1) : NULL;
    if (p != NULL) {
        if (n > 0)
            memcpy(p, s, n);
        p[n] = '\0';
    }
    return p;
}

static int pf_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

/* ASCII case-insensitive compare of at most n bytes of a against all of b */
static int pf_ieq_n(const char *a, size_t n, const char *b)
{
    size_t i;
    if (strlen(b) != n)
        return 0;
    for (i = 0; i < n; i++) {
        if (pf_lower((unsigned char)a[i]) != pf_lower((unsigned char)b[i]))
            return 0;
    }
    return 1;
}

static void pf_mark_dirty(PfJsPage *pg)
{
    pg->dirty = 1;
    pg->notify = 1;
}

static void pf_flush(PfJsPage *pg)
{
    if (pg->notify && !pg->closing) {
        pg->notify = 0;
        if (pg->cfg.host.changed != NULL)
            pg->cfg.host.changed(pg->cfg.host.ctx);
    }
}

static int pf_vec_push(PfVec *v, JSValue val)
{
    JSValue *nv;
    int ncap;
    if (v->n == v->cap) {
        ncap = (v->cap > 0) ? v->cap * 2 : 8;
        nv = (JSValue *)realloc(v->v, sizeof(JSValue) * (size_t)ncap);
        if (nv == NULL)
            return -1;
        v->v = nv;
        v->cap = ncap;
    }
    v->v[v->n++] = val;
    return 0;
}

static void pf_vec_free(JSContext *ctx, PfVec *v)
{
    int i;
    for (i = 0; i < v->n; i++)
        JS_FreeValue(ctx, v->v[i]);
    free(v->v);
    v->v = NULL;
    v->n = v->cap = 0;
}

static JSValue pf_throw_dom(JSContext *ctx, PfDomStatus st, const char *what)
{
    const char *name = "Error";
    JSValue e;
    char msg[160];

    switch (st) {
    case PF_DOM_ERR_HIERARCHY: name = "HierarchyRequestError"; break;
    case PF_DOM_ERR_NOT_FOUND: name = "NotFoundError"; break;
    case PF_DOM_ERR_SYNTAX:    name = "SyntaxError"; break;
    case PF_DOM_ERR_ARG:       name = "InvalidCharacterError"; break;
    case PF_DOM_ERR_WRONG_DOC: name = "WrongDocumentError"; break;
    case PF_DOM_ERR_MEMORY:    return JS_ThrowOutOfMemory(ctx);
    case PF_DOM_ERR_TYPE:
        return JS_ThrowTypeError(ctx, "%s: wrong kind of node", what);
    default: break;
    }
    e = JS_NewError(ctx);
    if (JS_IsException(e))
        return e;
    sprintf(msg, "%.80s: %.60s", what, pf_dom_status_str(st));
    JS_DefinePropertyValueStr(ctx, e, "name", JS_NewString(ctx, name),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    JS_DefinePropertyValueStr(ctx, e, "message", JS_NewString(ctx, msg),
                              JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
    return JS_Throw(ctx, e);
}

/* ------------------------------------------------------------------ */
/* URLs and origins                                                    */
/*
 * This is the authority for "which host does this URL name" and for the
 * same-origin decision. The prelude has its own URL code, but that is only
 * used to resolve relative references and to fill in location.*; nothing
 * that is a security decision relies on it. Anything this function does not
 * fully understand is refused rather than guessed at, so that it can never
 * disagree with the host's HTTP code about where a request goes.
 */

static int pf_is_alnum(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z');
}

static int pf_is_hex(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

/* Append path/query bytes, percent-encoding everything a transport could
 * read differently (controls, space, backslash, non-ASCII). Stops at '#'. */
static char *pf_url_copy_tail(char *o, const char *p)
{
    static const char hex[] = "0123456789ABCDEF";
    unsigned char c;

    for (; *p != '\0' && *p != '#'; p++) {
        c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f || c == '\\' || c == '"' || c == '<' ||
            c == '>' || c == '`') {
            *o++ = '%';
            *o++ = hex[c >> 4];
            *o++ = hex[c & 15];
        } else {
            *o++ = (char)c;
        }
    }
    return o;
}

/*
 * Check and canonicalize an absolute URL.
 *   http / https : "scheme://host[:port]/path[?query]" - scheme and host
 *                  lower case, default port dropped, fragment dropped.
 *                  Refused (PF_URL_BAD): user info ('@'), backslash,
 *                  whitespace, control or non-ASCII bytes or '%' in the
 *                  authority, an empty host, a port that is not 1..65535.
 *   file         : "file:///path", only with an empty or "localhost" host.
 * *url_out (and *origin_out for http/https) are malloc'd; both may be NULL
 * pointers if not wanted. Returns PF_URL_*.
 */
/*
 * Numeric hosts. A WHATWG parser rewrites any host whose last label is a
 * number (decimal, 0x hex, or octal-looking) into dotted-quad IPv4
 * ("2130706433", "0x7f000001", "0177.0.0.1" and "127.1" all become
 * 127.0.0.1), and IPv6 literals into their shortest form. Accepting those
 * spellings as written would let the host checked here differ from the
 * host the transport connects to, so only the canonical spelling passes.
 */
static int pf_host_numeric_ok(const char *h, size_t n)
{
    size_t i, start = 0, labels = 0, last_s = 0, last_e;
    int last_numeric = 1;

    if (n > 0 && h[n - 1] == '.')
        n--;                                  /* "1.2.3.4." trailing dot */
    if (n == 0)
        return 1;
    for (i = 0; i <= n; i++) {
        if (i == n || h[i] == '.') {
            last_s = start;
            labels++;
            start = i + 1;
        }
    }
    last_e = n;
    if (last_e == last_s)
        return 1;                             /* empty last label: not numeric */
    if (last_e - last_s >= 2 && h[last_s] == '0' &&
        (h[last_s + 1] == 'x' || h[last_s + 1] == 'X'))
        last_numeric = 1;                     /* 0x...: always "a number" */
    else
        for (i = last_s; i < last_e; i++)
            if (h[i] < '0' || h[i] > '9') {
                last_numeric = 0;
                break;
            }
    if (!last_numeric)
        return 1;                             /* a name, not an address */
    /* an address: exactly a.b.c.d, decimal 0..255, no leading zeros */
    if (labels != 4)
        return 0;
    start = 0;
    for (i = 0; i <= n; i++) {
        if (i == n || h[i] == '.') {
            size_t len = i - start, k;
            unsigned v = 0;
            if (len == 0 || len > 3 || (len > 1 && h[start] == '0'))
                return 0;
            for (k = start; k < i; k++) {
                if (h[k] < '0' || h[k] > '9')
                    return 0;
                v = v * 10 + (unsigned)(h[k] - '0');
            }
            if (v > 255)
                return 0;
            start = i + 1;
        }
    }
    return 1;
}

/* "[...]" literal: must be exactly what inet_ntop would print. */
static int pf_host_ipv6_ok(const char *h, size_t n)
{
    char in[64], out[64];
    unsigned char bin[16];
    size_t i;

    if (n < 3 || n - 2 >= sizeof(in))
        return 0;
    for (i = 0; i < n - 2; i++)
        in[i] = (char)pf_lower((unsigned char)h[i + 1]);
    in[n - 2] = '\0';
    if (inet_pton(AF_INET6, in, bin) != 1)
        return 0;
    if (inet_ntop(AF_INET6, bin, out, sizeof(out)) == NULL)
        return 0;
    return strcmp(in, out) == 0;
}

static int pf_url_canon(const char *in, char **url_out, char **origin_out)
{
    const char *p = in;
    const char *auth;
    const char *end;
    const char *hend;
    const char *q;
    char *buf;
    char *o;
    size_t n;
    size_t olen;
    long port = -1;
    int https = 0;
    int is_file = 0;

    if (url_out != NULL)
        *url_out = NULL;
    if (origin_out != NULL)
        *origin_out = NULL;
    if (in == NULL)
        return PF_URL_BAD;
    while (pf_is_alnum((unsigned char)*p) || *p == '+' || *p == '-' ||
           *p == '.')
        p++;
    if (p == in || *p != ':' || !((in[0] >= 'a' && in[0] <= 'z') ||
                                   (in[0] >= 'A' && in[0] <= 'Z')))
        return PF_URL_BAD;
    n = (size_t)(p - in);
    if (pf_ieq_n(in, n, "https"))
        https = 1;
    else if (pf_ieq_n(in, n, "file"))
        is_file = 1;
    else if (!pf_ieq_n(in, n, "http"))
        return PF_URL_OTHER;
    p++;
    if (p[0] != '/' || p[1] != '/')
        return PF_URL_BAD;
    auth = p + 2;
    for (end = auth; *end != '\0' && *end != '/' && *end != '?' &&
                     *end != '#'; end++) {
        unsigned char c = (unsigned char)*end;
        if (c <= 0x20 || c >= 0x7f || c == '\\' || c == '@' || c == '%')
            return PF_URL_BAD;
    }
    n = strlen(in);
    if (n > PF_MAX_BLOB)
        return PF_URL_BAD;
    buf = (char *)malloc(n * 3 + 16);
    if (buf == NULL)
        return PF_URL_BAD;
    o = buf;

    if (is_file) {
        if (!(end == auth || pf_ieq_n(auth, (size_t)(end - auth),
                                      "localhost")) || *end != '/') {
            free(buf);
            return PF_URL_BAD;
        }
        memcpy(o, "file://", 7);
        o += 7;
        o = pf_url_copy_tail(o, end);
        *o = '\0';
        if (url_out != NULL)
            *url_out = buf;
        else
            free(buf);
        return PF_URL_FILE;
    }

    /* host[:port] */
    hend = end;
    if (*auth == '[') {
        for (q = auth + 1; q < end && *q != ']'; q++) {
            if (!pf_is_hex((unsigned char)*q) && *q != ':' && *q != '.')
                goto bad;
        }
        if (q == end || q == auth + 1)
            goto bad;
        hend = q + 1;
        if (!pf_host_ipv6_ok(auth, (size_t)(hend - auth)))
            goto bad;                    /* non-canonical spelling */
        if (hend != end && *hend != ':')
            goto bad;
    } else {
        for (q = auth; q < end; q++) {
            if (*q == ':') {
                hend = q;
                break;
            }
        }
        if (hend == auth)
            goto bad;
        for (q = auth; q < hend; q++) {
            if (!pf_is_alnum((unsigned char)*q) && *q != '-' && *q != '.' &&
                *q != '_')
                goto bad;
        }
        if (!pf_host_numeric_ok(auth, (size_t)(hend - auth)))
            goto bad;                    /* "2130706433", "0x7f000001", "127.1" */
    }
    if (hend != end) {                   /* ":port", possibly empty */
        q = hend + 1;
        if (end - q > 5)
            goto bad;
        if (q < end) {
            port = 0;
            for (; q < end; q++) {
                if (*q < '0' || *q > '9')
                    goto bad;
                port = port * 10 + (*q - '0');
            }
            if (port < 1 || port > 65535)
                goto bad;
            if (port == (https ? 443 : 80))
                port = -1;
        }
    }
    memcpy(o, https ? "https://" : "http://", https ? 8 : 7);
    o += https ? 8 : 7;
    for (q = auth; q < hend; q++)
        *o++ = (char)pf_lower((unsigned char)*q);
    if (port >= 0) {
        sprintf(o, ":%ld", port);
        o += strlen(o);
    }
    olen = (size_t)(o - buf);
    if (origin_out != NULL) {
        *origin_out = pf_memdup0(buf, olen);
        if (*origin_out == NULL)
            goto bad;
    }
    if (*end != '/')
        *o++ = '/';
    o = pf_url_copy_tail(o, end);
    *o = '\0';
    if (url_out != NULL)
        *url_out = buf;
    else
        free(buf);
    return PF_URL_HTTP;
bad:
    free(buf);
    return PF_URL_BAD;
}

/* ------------------------------------------------------------------ */
/* doomed nodes                                                        */

static void pf_doom(PfJsPage *pg, PfNode *node)
{
    PfNode **nl;
    size_t ncap;

    if (pg->closing || node == NULL || pf_node_parent(node) != NULL ||
        pf_node_type(node) == PF_NODE_DOCUMENT ||
        pf_node_user(node) != NULL)
        return;
    if (pg->doomed_n == pg->doomed_cap) {
        ncap = (pg->doomed_cap > 0) ? pg->doomed_cap * 2 : 32;
        nl = (PfNode **)realloc(pg->doomed, ncap * sizeof(*nl));
        if (nl == NULL)
            return;                 /* stays allocated until pf_dom_free() */
        pg->doomed = nl;
        pg->doomed_cap = ncap;
    }
    pg->doomed[pg->doomed_n++] = node;
    pf_node_set_user(node, &pg->doom_mark);
}

static void pf_undoom(PfJsPage *pg, PfNode *node)
{
    size_t i;
    for (i = pg->doomed_n; i-- > 0;) {
        if (pg->doomed[i] == node) {
            pg->doomed[i] = pg->doomed[--pg->doomed_n];
            break;
        }
    }
    pf_node_set_user(node, NULL);
}

/* 1 if any descendant of root has something in its user slot */
static int pf_subtree_in_use(PfNode *root)
{
    PfNode *n = pf_node_first_child(root);
    PfNode *next;

    while (n != NULL) {
        if (pf_node_user(n) != NULL)
            return 1;
        next = pf_node_first_child(n);
        while (next == NULL) {
            next = pf_node_next_sibling(n);
            if (next != NULL)
                break;
            n = pf_node_parent(n);
            if (n == NULL || n == root)
                return 0;
        }
        n = next;
    }
    return 0;
}

static int pf_reconcile(PfJsPage *pg);

size_t pf_jsdom_reclaim(PfJsPage *pg)
{
    size_t i;
    size_t freed = 0;
    PfNode *node;

    if (pg == NULL || pg->in_call || pg->closing)
        return 0;
    /* The host may have moved or removed nodes itself. Bring the wrapper
       links in step with the tree, then let the collector find the wrapper
       cycles that became unreachable; their nodes land on the doomed list. */
    if (pf_reconcile(pg) > 0)
        JS_RunGC(JS_GetRuntime(pg->ctx));
    for (i = 0; i < pg->doomed_n; i++) {
        node = pg->doomed[i];
        if (pf_node_user(node) != (void *)&pg->doom_mark)
            continue;
        pf_node_set_user(node, NULL);
        if (pf_node_parent(node) == NULL && !pf_subtree_in_use(node)) {
            pf_node_destroy(node);
            freed++;
        }
    }
    pg->doomed_n = 0;
    return freed;
}

/* ------------------------------------------------------------------ */
/* wrappers                                                            */

static PfWrap *pf_wrap_of(PfJsPage *pg, PfNode *node)
{
    void *u = (node != NULL) ? pf_node_user(node) : NULL;
    if (u == NULL || u == (void *)&pg->doom_mark)
        return NULL;
    return (PfWrap *)u;
}

/* child and parent take a reference to each other */
static void pf_link(JSContext *ctx, PfWrap *kid, PfWrap *parent)
{
    kid->parent = parent;
    kid->prev = NULL;
    kid->next = parent->first_kid;
    if (parent->first_kid != NULL)
        parent->first_kid->prev = kid;
    parent->first_kid = kid;
    JS_DupValue(ctx, parent->obj);
    JS_DupValue(ctx, kid->obj);
}

/* Undo pf_link(). Either object may be freed by this: the caller must not
 * use 'kid' or its old parent afterwards unless it holds its own reference. */
static void pf_unlink(JSRuntime *rt, PfWrap *kid)
{
    PfWrap *parent = kid->parent;
    JSValue pobj;
    JSValue kobj;

    if (parent == NULL)
        return;
    if (kid->prev != NULL)
        kid->prev->next = kid->next;
    else
        parent->first_kid = kid->next;
    if (kid->next != NULL)
        kid->next->prev = kid->prev;
    kid->parent = kid->next = kid->prev = NULL;
    pobj = parent->obj;
    kobj = kid->obj;
    JS_FreeValueRT(rt, pobj);
    JS_FreeValueRT(rt, kobj);
}

static void pf_wrap_finalizer(JSRuntime *rt, JSValue val)
{
    PfWrap *w = (PfWrap *)JS_GetOpaque(val, pf_node_class);
    PfJsPage *pg = (PfJsPage *)JS_GetRuntimeOpaque(rt);

    if (w == NULL)
        return;
    /* Links only still exist here when a whole cycle is being collected;
       drop them so no other finalizer follows a pointer to this struct. */
    while (w->first_kid != NULL)
        pf_unlink(rt, w->first_kid);
    if (w->parent != NULL)
        pf_unlink(rt, w);
    if (pg != NULL) {
        if (w->all_prev != NULL)
            w->all_prev->all_next = w->all_next;
        else
            pg->all = w->all_next;
        if (w->all_next != NULL)
            w->all_next->all_prev = w->all_prev;
        if ((w->flags & (PF_W_SCRIPTABLE | PF_W_STARTED)) == PF_W_SCRIPTABLE)
            pg->scriptable--;
    }
    if (w->node != NULL && pf_node_user(w->node) == (void *)w) {
        pf_node_set_user(w->node, NULL);
        if (pg != NULL)
            pf_doom(pg, w->node);
    }
    js_free_rt(rt, w);
}

static void pf_wrap_mark(JSRuntime *rt, JSValueConst val,
                         JS_MarkFunc *mark_func)
{
    PfWrap *w = (PfWrap *)JS_GetOpaque(val, pf_node_class);
    PfWrap *k;

    if (w == NULL)
        return;
    if (w->parent != NULL)
        JS_MarkValue(rt, w->parent->obj, mark_func);
    for (k = w->first_kid; k != NULL; k = k->next)
        JS_MarkValue(rt, k->obj, mark_func);
}

static const JSClassDef pf_node_class_def = {
    "Node", pf_wrap_finalizer, pf_wrap_mark, NULL, NULL
};

/* Make the wrapper of one node whose parent (if any) is already wrapped.
 * Returns a new reference. */
static JSValue pf_wrap_new(JSContext *ctx, PfJsPage *pg, PfNode *node)
{
    PfWrap *w;
    PfWrap *pw;
    JSValue obj;
    int proto;

    if (pf_node_user(node) == (void *)&pg->doom_mark)
        pf_undoom(pg, node);
    switch (pf_node_type(node)) {
    case PF_NODE_ELEMENT:  proto = PF_PROTO_ELEMENT; break;
    case PF_NODE_DOCUMENT: proto = PF_PROTO_DOCUMENT; break;
    case PF_NODE_FRAGMENT: proto = PF_PROTO_FRAGMENT; break;
    case PF_NODE_DOCTYPE:  proto = PF_PROTO_DOCTYPE; break;
    case PF_NODE_COMMENT:
    case PF_NODE_PI:       proto = PF_PROTO_COMMENT; break;
    default:               proto = PF_PROTO_TEXT; break;
    }
    w = (PfWrap *)js_mallocz(ctx, sizeof(*w));
    if (w == NULL)
        return JS_EXCEPTION;
    obj = JS_NewObjectProtoClass(ctx, pg->protos[proto], pf_node_class);
    if (JS_IsException(obj)) {
        js_free(ctx, w);
        return obj;
    }
    w->node = node;
    w->obj = obj;
    JS_SetOpaque(obj, w);
    pf_node_set_user(node, w);
    w->all_next = pg->all;
    if (pg->all != NULL)
        pg->all->all_prev = w;
    pg->all = w;
    pw = pf_wrap_of(pg, pf_node_parent(node));
    if (pw != NULL)
        pf_link(ctx, w, pw);
    return obj;
}

/* The wrapper of a node (new reference), JS_NULL for NULL, or JS_EXCEPTION. */
static JSValue pf_wrap(JSContext *ctx, PfJsPage *pg, PfNode *node)
{
    PfWrap *w;
    PfNode *n;
    PfNode **chain;
    PfNode *one[1];
    size_t depth = 0;
    size_t i;
    JSValue prev;
    JSValue obj;

    if (node == NULL)
        return JS_NULL;
    w = pf_wrap_of(pg, node);
    if (w != NULL)
        return JS_DupValue(ctx, w->obj);

    /* wrap the unwrapped ancestors first, top down */
    for (n = node; n != NULL && pf_wrap_of(pg, n) == NULL;
         n = pf_node_parent(n))
        depth++;
    if (depth == 1) {
        chain = one;
    } else {
        chain = (PfNode **)malloc(depth * sizeof(*chain));
        if (chain == NULL)
            return JS_ThrowOutOfMemory(ctx);
    }
    for (n = node, i = 0; i < depth; n = pf_node_parent(n), i++)
        chain[i] = n;
    prev = JS_UNDEFINED;
    for (i = depth; i-- > 0;) {
        obj = pf_wrap_new(ctx, pg, chain[i]);
        JS_FreeValue(ctx, prev);    /* its new child holds it now */
        prev = obj;
        if (JS_IsException(obj))
            break;
    }
    if (chain != one)
        free(chain);
    return prev;
}

static PfWrap *pf_this_wrap(JSContext *ctx, JSValueConst v)
{
    PfWrap *w = (PfWrap *)JS_GetOpaque(v, pf_node_class);
    if (w == NULL)
        JS_ThrowTypeError(ctx, "not a DOM node");
    return w;
}

static PfNode *pf_this_node(JSContext *ctx, JSValueConst v)
{
    PfWrap *w = pf_this_wrap(ctx, v);
    return (w != NULL) ? w->node : NULL;
}

/* Bring one wrapper's parent link in step with the DOM. Returns 0, or -1
 * with an exception pending. */
static int pf_relink(JSContext *ctx, PfJsPage *pg, PfWrap *w)
{
    PfNode *np = pf_node_parent(w->node);
    PfWrap *pw;
    JSValue hold;
    JSValue pv;
    int r = 0;

    if (((w->parent != NULL) ? w->parent->node : NULL) == np)
        return 0;
    hold = JS_DupValue(ctx, w->obj);
    pf_unlink(JS_GetRuntime(ctx), w);
    if (np != NULL) {
        pv = pf_wrap(ctx, pg, np);
        if (JS_IsException(pv)) {
            r = -1;
        } else {
            pw = pf_wrap_of(pg, np);
            if (pw != NULL)
                pf_link(ctx, w, pw);
            JS_FreeValue(ctx, pv);
        }
    }
    JS_FreeValue(ctx, hold);
    return r;
}

/* Re-link every wrapped child of w that the DOM has moved elsewhere. */
static int pf_sync_kids(JSContext *ctx, PfJsPage *pg, PfWrap *w)
{
    PfWrap *k;
    int r = 0;

    /* pf_relink() takes the child out of this list, so restart each time */
    for (;;) {
        for (k = w->first_kid; k != NULL; k = k->next) {
            if (pf_node_parent(k->node) != w->node)
                break;
        }
        if (k == NULL)
            break;
        if (pf_relink(ctx, pg, k) < 0)
            r = -1;
    }
    return r;
}

/*
 * Re-link every wrapper whose node the host moved or removed behind our
 * back (the tree natives keep the links right for everything scripts do).
 * Returns the number of wrappers that were out of step.
 */
static int pf_reconcile(PfJsPage *pg)
{
    JSContext *ctx = pg->ctx;
    PfVec moved;
    PfWrap *w;
    int i;
    int n;

    memset(&moved, 0, sizeof(moved));
    for (w = pg->all; w != NULL; w = w->all_next) {
        if (((w->parent != NULL) ? w->parent->node : NULL) !=
            pf_node_parent(w->node)) {
            /* hold a reference: re-linking one may free others */
            if (pf_vec_push(&moved, JS_DupValue(ctx, w->obj)) < 0)
                JS_FreeValue(ctx, w->obj);
        }
    }
    n = moved.n;
    for (i = 0; i < moved.n; i++) {
        w = (PfWrap *)JS_GetOpaque(moved.v[i], pf_node_class);
        if (w != NULL && pf_relink(ctx, pg, w) < 0)
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    pf_vec_free(ctx, &moved);
    return n;
}

static void pf_mark_started(PfJsPage *pg, PfWrap *w)
{
    if ((w->flags & (PF_W_SCRIPTABLE | PF_W_STARTED)) == PF_W_SCRIPTABLE)
        pg->scriptable--;
    w->flags |= PF_W_STARTED;
}

/* The not-yet-run createElement() scripts in a subtree (root included), in
 * document order, as counted references. */
static void pf_collect_scripts(JSContext *ctx, PfJsPage *pg, PfNode *root,
                               PfVec *out)
{
    PfNode *n = root;
    PfNode *next;
    PfWrap *w;

    if (pg->scriptable <= 0)
        return;
    while (n != NULL) {
        w = pf_wrap_of(pg, n);
        if (w != NULL &&
            (w->flags & (PF_W_SCRIPTABLE | PF_W_STARTED)) == PF_W_SCRIPTABLE) {
            if (pf_vec_push(out, JS_DupValue(ctx, w->obj)) < 0)
                JS_FreeValue(ctx, w->obj);
        }
        /* an unwrapped node has no wrapped descendants: skip its subtree */
        next = (w != NULL) ? pf_node_first_child(n) : NULL;
        while (next == NULL) {
            if (n == root)
                return;
            next = pf_node_next_sibling(n);
            if (next == NULL) {
                n = pf_node_parent(n);
                if (n == NULL)
                    return;
            }
        }
        n = next;
    }
}

static int pf_is_connected(PfJsPage *pg, PfNode *n)
{
    PfNode *docn = pf_dom_document(pg->doc);
    for (; n != NULL; n = pf_node_parent(n)) {
        if (n == docn)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* scripts                                                             */

static const char *const pf_js_types[] = {
    "text/javascript", "application/javascript", "text/ecmascript",
    "application/ecmascript", "application/x-javascript",
    "text/x-javascript", "text/jscript", "text/livescript",
    "application/x-ecmascript", "text/x-ecmascript", NULL
};

/* 1 if this <script> element holds classic JavaScript */
static int pf_script_is_js(PfNode *node)
{
    const char *t = pf_attr_get(node, "type", NULL);
    const char *e;
    size_t n;
    int i;

    if (t != NULL) {
        while (*t == ' ' || *t == '\t' || *t == '\n' || *t == '\r')
            t++;
    }
    if (t == NULL || *t == '\0') {
        t = pf_attr_get(node, "language", NULL);
        if (t == NULL || *t == '\0')
            return 1;
        n = strlen(t);
        return (n >= 10 && pf_ieq_n(t, 10, "javascript")) ||
               pf_ieq_n(t, n, "jscript") || pf_ieq_n(t, n, "livescript") ||
               pf_ieq_n(t, n, "ecmascript");
    }
    e = t;
    while (*e != '\0' && *e != ';' && *e != ' ' && *e != '\t' &&
           *e != '\n' && *e != '\r')
        e++;
    n = (size_t)(e - t);
    for (i = 0; pf_js_types[i] != NULL; i++) {
        if (pf_ieq_n(t, n, pf_js_types[i]))
            return 1;
    }
    /* text/javascript1.0 ... 1.5 */
    return n == 18 && pf_ieq_n(t, 15, "text/javascript") && t[15] == '1' &&
           t[16] == '.';
}

/* Call a prelude hook. Must be inside pf_js_begin()/pf_js_end(). Returns 0
 * and the result in *ret (if ret != NULL), or -1 after reporting the error. */
static int pf_hook(PfJsPage *pg, int hook, int argc, JSValueConst *argv,
                   JSValue *ret)
{
    JSValue r = JS_Call(pg->ctx, pg->hooks[hook], JS_UNDEFINED, argc, argv);
    if (JS_IsException(r)) {
        pf_js_report_error(pg->js);
        return -1;
    }
    if (ret != NULL)
        *ret = r;
    else
        JS_FreeValue(pg->ctx, r);
    return 0;
}

/* Same from outside the engine. Returns -1 if busy or the hook threw. */
static int pf_host_hook(PfJsPage *pg, int hook, int argc, JSValueConst *argv,
                        JSValue *ret)
{
    int r;
    if (pf_js_begin(pg->js) != PF_JS_OK)
        return -1;
    r = pf_hook(pg, hook, argc, argv, ret);
    pf_js_end(pg->js);
    return r;
}

/* Dispatch a simple event from the host side; target JS_NULL = window.
 * Returns 1 unless cancelled. */
static int pf_fire(PfJsPage *pg, JSValueConst target, const char *type,
                   unsigned flags)
{
    JSContext *ctx = pg->ctx;
    JSValue argv[3];
    JSValue ret = JS_UNDEFINED;
    int ok = 1;

    argv[0] = JS_DupValue(ctx, target);
    argv[1] = JS_NewString(ctx, type);
    argv[2] = JS_NewInt32(ctx, (int)flags);
    if (!JS_IsException(argv[1]) &&
        pf_host_hook(pg, PF_H_EVENT, 3, argv, &ret) == 0) {
        ok = JS_ToBool(ctx, ret) != 0;
        JS_FreeValue(ctx, ret);
    } else if (JS_IsException(argv[1])) {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeValue(ctx, argv[0]);
    JS_FreeValue(ctx, argv[1]);
    return ok;
}

/* Resolve a URL against the page's base. malloc'd, or NULL. */
static char *pf_resolve_url(PfJsPage *pg, const char *url)
{
    JSContext *ctx = pg->ctx;
    JSValue arg = JS_NewString(ctx, url);
    JSValue ret = JS_UNDEFINED;
    const char *s;
    char *out = NULL;

    if (JS_IsException(arg)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return NULL;
    }
    if (pf_host_hook(pg, PF_H_RESOLVE, 1, &arg, &ret) == 0) {
        s = JS_ToCString(ctx, ret);
        if (s != NULL) {
            out = pf_strdup(s);
            JS_FreeCString(ctx, s);
        } else {
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeValue(ctx, ret);
    }
    JS_FreeValue(ctx, arg);
    return out;
}

static void pf_console_str(PfJsPage *pg, int level, const char *a,
                           const char *b)
{
    char buf[1200];
    sprintf(buf, "%.80s%.1100s", a, b);
    pf_js_console(pg->js, level, buf, strlen(buf));
}

/* Run one <script> element from outside the engine. Returns 1 if script
 * text was evaluated. */
static int pf_exec_script(PfJsPage *pg, JSValueConst obj, PfNode *node)
{
    JSContext *ctx = pg->ctx;
    const char *src = pf_attr_get(node, "src", NULL);
    char *url = NULL;
    char *data = NULL;
    char *text = NULL;
    const char *code;
    size_t len = 0;
    char name[64];
    char err[1024];
    JSValue argv[2];
    int rc;
    int external = (src != NULL);

    if (pg->scripts_started >= PF_MAX_SCRIPTS)
        return 0;
    pg->scripts_started++;

    if (external) {
        rc = -1;
        if (*src != '\0')
            url = pf_resolve_url(pg, src);
        if (url != NULL) {
            /* same rules as for requests: a well-formed http(s) URL, or a
               local file for a local page; nothing else is fetched */
            char *canon = NULL;
            int kind = pf_url_canon(url, &canon, NULL);
            if (kind == PF_URL_HTTP ||
                (kind == PF_URL_FILE && pg->page_kind == PF_URL_FILE &&
                 (pg->cfg.flags & PF_JSDOM_ALLOW_FILE_ACCESS))) {
                free(url);
                url = canon;
            } else {
                free(canon);
                pf_console_str(pg, PF_JS_CONSOLE_WARN,
                               "script URL refused: ", url);
                free(url);
                url = NULL;
            }
        }
        if (url != NULL && pg->cfg.host.fetch_script != NULL)
            rc = pg->cfg.host.fetch_script(pg->cfg.host.ctx, url, &data,
                                           &len);
        if (rc != 0 || (data == NULL && len > 0) || len > PF_MAX_BLOB) {
            if (rc == 0 && data != NULL && pg->cfg.host.release != NULL)
                pg->cfg.host.release(pg->cfg.host.ctx, data);
            pf_console_str(pg, PF_JS_CONSOLE_WARN, "script not loaded: ",
                           (url != NULL) ? url : src);
            free(url);
            pf_fire(pg, obj, "error", 0);
            return 0;
        }
        code = (data != NULL) ? data : "";
        if (len >= 3 && (unsigned char)code[0] == 0xEF &&
            (unsigned char)code[1] == 0xBB && (unsigned char)code[2] == 0xBF) {
            code += 3;
            len -= 3;
        }
    } else {
        text = pf_node_text_content(node, &len);
        if (text == NULL || len == 0) {
            pf_free(text);
            return 0;
        }
        code = text;
        sprintf(name, "<inline script %d>", ++pg->inline_n);
    }

    JS_FreeValue(ctx, pg->current_script);
    pg->current_script = JS_DupValue(ctx, obj);
    rc = pf_js_eval(pg->js, code, len, external ? url : name, err,
                    sizeof(err));
    pg->scripts_run++;
    if (rc != PF_JS_OK) {
        pf_console_str(pg, PF_JS_CONSOLE_ERROR, "Uncaught ", err);
        argv[0] = JS_NewString(ctx, err);
        argv[1] = JS_NewString(ctx, external ? url : name);
        if (!JS_IsException(argv[0]) && !JS_IsException(argv[1]))
            pf_host_hook(pg, PF_H_SCRIPT_ERROR, 2, argv, NULL);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, argv[0]);
        JS_FreeValue(ctx, argv[1]);
    }
    /* what the script passed to document.write() goes in after it */
    pg->parser_inserting = 1;
    argv[0] = JS_FALSE;
    pf_host_hook(pg, PF_H_FLUSH_WRITE, 1, argv, NULL);
    pg->parser_inserting = 0;
    JS_FreeValue(ctx, pg->current_script);
    pg->current_script = JS_NULL;

    if (external) {
        if (data != NULL && pg->cfg.host.release != NULL)
            pg->cfg.host.release(pg->cfg.host.ctx, data);
        free(url);
        pf_fire(pg, obj, "load", 0);
    } else {
        pf_free(text);
    }
    return 1;
}

/* Run, in document order, every script the parser (or document.write) put
 * in the tree that has not been looked at yet. Deferred and async ones are
 * only collected. */
static void pf_scan_scripts(PfJsPage *pg, PfVec *defer, PfVec *async)
{
    JSContext *ctx = pg->ctx;
    PfNode *docn = pf_dom_document(pg->doc);
    PfNodeList *list;
    PfNode *found;
    PfWrap *w;
    JSValue obj;
    size_t i;

    for (;;) {
        list = pf_node_get_elements_by_tag(docn, "script");
        if (list == NULL)
            return;
        found = NULL;
        for (i = 0; i < list->count; i++) {
            w = pf_wrap_of(pg, list->items[i]);
            if (w == NULL || !(w->flags & PF_W_STARTED)) {
                found = list->items[i];
                break;
            }
        }
        pf_nodelist_free(list);
        if (found == NULL)
            return;
        obj = pf_wrap(ctx, pg, found);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            return;
        }
        w = pf_wrap_of(pg, found);
        pf_mark_started(pg, w);
        if (!pf_script_is_js(found)) {
            JS_FreeValue(ctx, obj);
        } else if (pf_attr_has(found, "src") && defer != NULL &&
                   pf_attr_has(found, "async")) {
            if (pf_vec_push(async, obj) < 0)
                JS_FreeValue(ctx, obj);
        } else if (pf_attr_has(found, "src") && defer != NULL &&
                   pf_attr_has(found, "defer")) {
            if (pf_vec_push(defer, obj) < 0)
                JS_FreeValue(ctx, obj);
        } else {
            pf_exec_script(pg, obj, found);
            JS_FreeValue(ctx, obj);
        }
    }
}

/* Run the external scripts that scripts added. Returns how many. */
static int pf_run_pending(PfJsPage *pg)
{
    JSContext *ctx = pg->ctx;
    JSValue obj;
    PfWrap *w;
    int n = 0;
    int i;

    while (pg->pending.n > 0) {
        obj = pg->pending.v[0];
        for (i = 1; i < pg->pending.n; i++)
            pg->pending.v[i - 1] = pg->pending.v[i];
        pg->pending.n--;
        w = (PfWrap *)JS_GetOpaque(obj, pf_node_class);
        if (w != NULL)
            n += pf_exec_script(pg, obj, w->node);
        JS_FreeValue(ctx, obj);
    }
    return n;
}

/*
 * Called from the tree natives after a node went into the tree (and from
 * setAttribute("src")): a script element that a script adds to the document
 * runs. Inline text runs right here; an external one is queued for the next
 * safe point. Returns 0, or -1 with an (uncatchable) exception pending.
 */
static int pf_script_inserted(JSContext *ctx, PfJsPage *pg, PfWrap *w)
{
    JSValue saved;
    JSValue r;
    JSValue arg;
    char *text;
    size_t len = 0;
    int saved_pi;
    int timed_out;

    if (pg->parser_inserting ||
        (w->flags & (PF_W_SCRIPTABLE | PF_W_STARTED)) != PF_W_SCRIPTABLE ||
        !pf_node_is(w->node, "script") || !pf_is_connected(pg, w->node))
        return 0;
    if (!pf_script_is_js(w->node)) {
        pf_mark_started(pg, w);
        return 0;
    }
    if (pf_attr_has(w->node, "src")) {
        pf_mark_started(pg, w);
        if (pf_vec_push(&pg->pending, JS_DupValue(ctx, w->obj)) < 0)
            JS_FreeValue(ctx, w->obj);
        return 0;
    }
    text = pf_node_text_content(w->node, &len);
    if (text == NULL || len == 0) {
        pf_free(text);              /* may still get its text or src later */
        return 0;
    }
    pf_mark_started(pg, w);
    if (pg->scripts_started >= PF_MAX_SCRIPTS || len > PF_MAX_BLOB) {
        pf_free(text);
        return 0;
    }
    pg->scripts_started++;
    pg->scripts_run++;
    saved = pg->current_script;
    pg->current_script = JS_DupValue(ctx, w->obj);
    /* its document.write() output is its own and goes in after it */
    pf_hook(pg, PF_H_PUSH_WRITE, 0, NULL, NULL);
    if (!pf_js_compile_begin(pg->js, len)) {
        r = JS_EXCEPTION;
    } else {
        r = JS_Eval(ctx, text, len, "<inserted script>",
                    JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        pf_js_compile_end(pg->js);
        if (!JS_IsException(r))
            r = JS_EvalFunction(ctx, r);
    }
    pf_free(text);
    timed_out = JS_IsException(r) && pf_js_interrupted(pg->js);
    if (JS_IsException(r) && !timed_out)
        pf_js_report_error(pg->js);
    JS_FreeValue(ctx, r);
    if (!timed_out) {
        saved_pi = pg->parser_inserting;
        pg->parser_inserting = 1;
        arg = JS_TRUE;
        pf_hook(pg, PF_H_FLUSH_WRITE, 1, &arg, NULL);
        pg->parser_inserting = saved_pi;
    }
    JS_FreeValue(ctx, pg->current_script);
    pg->current_script = saved;
    /* out of time: the exception is still pending, stop the caller too */
    return timed_out ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* natives: tree walking                                               */

#define PF_NATIVE(name) \
    static JSValue name(JSContext *ctx, JSValueConst this_val, int argc, \
                        JSValueConst *argv, int magic)

static PfNode *pf_step_element(PfNode *n, int forward)
{
    while (n != NULL && pf_node_type(n) != PF_NODE_ELEMENT)
        n = forward ? pf_node_next_sibling(n) : pf_node_prev_sibling(n);
    return n;
}

PF_NATIVE(pf_n_nav)
{
    PfJsPage *pg = pf_page(ctx);
    PfNode *n = pf_this_node(ctx, this_val);
    PfNode *r = NULL;

    (void)argc; (void)argv;
    if (n == NULL)
        return JS_EXCEPTION;
    switch (magic) {
    case 0: r = pf_node_parent(n); break;
    case 1: r = pf_node_first_child(n); break;
    case 2: r = pf_node_last_child(n); break;
    case 3: r = pf_node_next_sibling(n); break;
    case 4: r = pf_node_prev_sibling(n); break;
    case 5:
        r = pf_node_parent(n);
        if (r != NULL && pf_node_type(r) != PF_NODE_ELEMENT)
            r = NULL;
        break;
    case 6: r = pf_step_element(pf_node_first_child(n), 1); break;
    case 7: r = pf_step_element(pf_node_last_child(n), 0); break;
    case 8: r = pf_step_element(pf_node_next_sibling(n), 1); break;
    case 9: r = pf_step_element(pf_node_prev_sibling(n), 0); break;
    default:
        if (pf_node_type(n) != PF_NODE_DOCUMENT)
            r = pf_dom_document(pg->doc);
        break;
    }
    return pf_wrap(ctx, pg, r);
}

PF_NATIVE(pf_n_info)
{
    PfJsPage *pg = pf_page(ctx);
    PfNode *n = pf_this_node(ctx, this_val);
    PfNode *c;
    const char *tag;
    char small[64];
    char *up;
    size_t len;
    size_t i;
    int count;
    JSValue v;

    (void)argc; (void)argv;
    if (n == NULL)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt32(ctx, (int)pf_node_type(n));
    case 1:                              /* nodeName */
        switch (pf_node_type(n)) {
        case PF_NODE_ELEMENT:
            tag = pf_node_tag(n);
            if (tag == NULL)
                return JS_NewString(ctx, "");
            len = strlen(tag);
            up = (len < sizeof(small)) ? small : (char *)malloc(len + 1);
            if (up == NULL)
                return JS_ThrowOutOfMemory(ctx);
            for (i = 0; i < len; i++)
                up[i] = (char)((tag[i] >= 'a' && tag[i] <= 'z')
                               ? tag[i] - 32 : tag[i]);
            v = JS_NewStringLen(ctx, up, len);
            if (up != small)
                free(up);
            return v;
        case PF_NODE_TEXT:     return JS_NewString(ctx, "#text");
        case PF_NODE_CDATA:    return JS_NewString(ctx, "#cdata-section");
        case PF_NODE_COMMENT:  return JS_NewString(ctx, "#comment");
        case PF_NODE_DOCUMENT: return JS_NewString(ctx, "#document");
        case PF_NODE_FRAGMENT: return JS_NewString(ctx, "#document-fragment");
        case PF_NODE_DOCTYPE:  return JS_NewString(ctx, "html");
        default:               return JS_NewString(ctx, "");
        }
    case 2:                              /* localName */
        tag = pf_node_tag(n);
        return (tag != NULL) ? JS_NewString(ctx, tag) : JS_NULL;
    case 3:
        return JS_NewBool(ctx, pf_is_connected(pg, n));
    case 4:
        count = 0;
        for (c = pf_node_first_child(n); c != NULL;
             c = pf_node_next_sibling(c)) {
            if (pf_node_type(c) == PF_NODE_ELEMENT)
                count++;
        }
        return JS_NewInt32(ctx, count);
    default:
        return JS_NewBool(ctx, pf_node_first_child(n) != NULL);
    }
}

/* Turn an array into a NodeList-like one (Array + item()). */
static JSValue pf_list_done(JSContext *ctx, PfJsPage *pg, JSValue arr)
{
    if (JS_SetPrototype(ctx, arr, pg->protos[PF_PROTO_LIST]) < 0) {
        JS_FreeValue(ctx, arr);
        return JS_EXCEPTION;
    }
    return arr;
}

/* childNodes (magic 0) / children (magic 1): a snapshot array */
PF_NATIVE(pf_n_kids)
{
    PfJsPage *pg = pf_page(ctx);
    PfNode *n = pf_this_node(ctx, this_val);
    PfNode *c;
    JSValue arr;
    JSValue v;
    unsigned idx = 0;

    (void)argc; (void)argv;
    if (n == NULL)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (c = pf_node_first_child(n); c != NULL; c = pf_node_next_sibling(c)) {
        if (magic == 1 && pf_node_type(c) != PF_NODE_ELEMENT)
            continue;
        v = pf_wrap(ctx, pg, c);
        if (JS_IsException(v) ||
            JS_SetPropertyUint32(ctx, arr, idx++, v) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return pf_list_done(ctx, pg, arr);
}

static JSValue pf_list_to_array(JSContext *ctx, PfJsPage *pg,
                                PfNodeList *list)
{
    JSValue arr;
    JSValue v;
    size_t i;

    if (list == NULL)
        return JS_ThrowOutOfMemory(ctx);
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        pf_nodelist_free(list);
        return arr;
    }
    for (i = 0; i < list->count; i++) {
        v = pf_wrap(ctx, pg, list->items[i]);
        if (JS_IsException(v) ||
            JS_SetPropertyUint32(ctx, arr, (unsigned)i, v) < 0) {
            JS_FreeValue(ctx, arr);
            pf_nodelist_free(list);
            return JS_EXCEPTION;
        }
    }
    pf_nodelist_free(list);
    return pf_list_done(ctx, pg, arr);
}

/* ------------------------------------------------------------------ */
/* natives: text and HTML                                              */

/*
 * innerHTML / textContent setter on an element or fragment. The DOM
 * detaches the old children; the wrapped ones stay alive for the scripts
 * that hold them, the rest become garbage for pf_jsdom_reclaim().
 */
static JSValue pf_replace_children(JSContext *ctx, PfJsPage *pg, PfWrap *w,
                                   int as_html, const char *s, size_t len)
{
    PfNode *node = w->node;
    PfNode **olds = NULL;
    PfNode *c;
    size_t n = 0;
    size_t i;
    PfDomStatus st;
    int r;

    for (c = pf_node_first_child(node); c != NULL; c = pf_node_next_sibling(c))
        n++;
    if (n > 0) {
        olds = (PfNode **)malloc(n * sizeof(*olds));
        if (olds == NULL)
            return JS_ThrowOutOfMemory(ctx);
        for (c = pf_node_first_child(node), i = 0; c != NULL && i < n;
             c = pf_node_next_sibling(c), i++)
            olds[i] = c;
    }
    st = as_html ? pf_node_set_inner_html(node, s, len)
                 : pf_node_set_text_content(node, s, len);
    pf_mark_dirty(pg);
    r = pf_sync_kids(ctx, pg, w);
    for (i = 0; i < n; i++) {
        if (pf_node_user(olds[i]) == NULL)
            pf_doom(pg, olds[i]);
    }
    free(olds);
    if (st != PF_DOM_OK)
        return pf_throw_dom(ctx, st, as_html ? "innerHTML" : "textContent");
    return (r < 0) ? JS_EXCEPTION : JS_UNDEFINED;
}

/* textContent (0) / data (1) getter */
PF_NATIVE(pf_n_text_get)
{
    PfNode *n = pf_this_node(ctx, this_val);
    const char *d;
    char *t;
    size_t len = 0;
    JSValue v;

    (void)argc; (void)argv;
    if (n == NULL)
        return JS_EXCEPTION;
    if (magic == 1) {
        d = pf_node_data(n, &len);
        return (d != NULL) ? JS_NewStringLen(ctx, d, len) : JS_NULL;
    }
    t = pf_node_text_content(n, &len);
    if (t == NULL)
        return JS_NULL;
    v = JS_NewStringLen(ctx, t, len);
    pf_free(t);
    return v;
}

/* textContent (0) / data (1) setter */
PF_NATIVE(pf_n_text_set)
{
    PfJsPage *pg = pf_page(ctx);
    PfWrap *w = pf_this_wrap(ctx, this_val);
    const char *s;
    size_t len = 0;
    PfNodeType t;
    PfDomStatus st;
    JSValue v;
    int owned = 0;

    if (w == NULL)
        return JS_EXCEPTION;
    t = pf_node_type(w->node);
    if (t == PF_NODE_DOCUMENT || t == PF_NODE_DOCTYPE)
        return JS_UNDEFINED;
    if (argc < 1 || JS_IsNull(argv[0]) ||
        (magic == 0 && JS_IsUndefined(argv[0]))) {
        s = "";
    } else {
        s = JS_ToCStringLen(ctx, &len, argv[0]);
        owned = 1;
    }
    if (s == NULL)
        return JS_EXCEPTION;
    if (magic == 0 && (t == PF_NODE_ELEMENT || t == PF_NODE_FRAGMENT)) {
        v = pf_replace_children(ctx, pg, w, 0, s, len);
    } else {
        st = pf_node_set_data(w->node, s, len);
        pf_mark_dirty(pg);
        v = (st == PF_DOM_OK) ? JS_UNDEFINED : pf_throw_dom(ctx, st, "data");
    }
    if (owned)
        JS_FreeCString(ctx, s);
    return v;
}

/* innerHTML (0) / outerHTML (1) getter */
PF_NATIVE(pf_n_html_get)
{
    PfNode *n = pf_this_node(ctx, this_val);
    char *t;
    size_t len = 0;
    JSValue v;

    (void)argc; (void)argv;
    if (n == NULL)
        return JS_EXCEPTION;
    t = (magic == 1) ? pf_node_outer_html(n, &len)
                     : pf_node_inner_html(n, &len);
    if (t == NULL)
        return JS_NewString(ctx, "");
    v = JS_NewStringLen(ctx, t, len);
    pf_free(t);
    return v;
}

PF_NATIVE(pf_n_html_set)
{
    PfJsPage *pg = pf_page(ctx);
    PfWrap *w = pf_this_wrap(ctx, this_val);
    const char *s;
    size_t len = 0;
    JSValue v;

    (void)magic;
    if (w == NULL)
        return JS_EXCEPTION;
    if (argc < 1 || JS_IsNull(argv[0]))
        return pf_replace_children(ctx, pg, w, 1, "", 0);
    s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (s == NULL)
        return JS_EXCEPTION;
    v = pf_replace_children(ctx, pg, w, 1, s, len);
    JS_FreeCString(ctx, s);
    return v;
}

/* ------------------------------------------------------------------ */
/* natives: attributes                                                 */

/* 0 getAttribute, 1 hasAttribute, 2 removeAttribute */
PF_NATIVE(pf_n_attr)
{
    PfJsPage *pg = pf_page(ctx);
    PfNode *n = pf_this_node(ctx, this_val);
    const char *name;
    const char *val;
    size_t len = 0;
    JSValue v = JS_UNDEFINED;
    PfDomStatus st;

    if (n == NULL)
        return JS_EXCEPTION;
    name = JS_ToCString(ctx, (argc > 0) ? argv[0] : JS_UNDEFINED);
    if (name == NULL)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        val = pf_attr_get(n, name, &len);
        v = (val != NULL) ? JS_NewStringLen(ctx, val, len) : JS_NULL;
        break;
    case 1:
        v = JS_NewBool(ctx, pf_attr_has(n, name));
        break;
    default:
        if (pf_attr_has(n, name)) {
            st = pf_attr_remove(n, name);
            pf_mark_dirty(pg);
            if (st != PF_DOM_OK)
                v = pf_throw_dom(ctx, st, "removeAttribute");
        }
        break;
    }
    JS_FreeCString(ctx, name);
    return v;
}

PF_NATIVE(pf_n_attr_set)
{
    PfJsPage *pg = pf_page(ctx);
    PfWrap *w = pf_this_wrap(ctx, this_val);
    const char *name;
    const char *val;
    const char *old;
    size_t len = 0;
    size_t old_len = 0;
    PfDomStatus st = PF_DOM_OK;
    int is_src;

    (void)magic;
    if (w == NULL)
        return JS_EXCEPTION;
    name = JS_ToCString(ctx, (argc > 0) ? argv[0] : JS_UNDEFINED);
    if (name == NULL)
        return JS_EXCEPTION;
    val = JS_ToCStringLen(ctx, &len, (argc > 1) ? argv[1] : JS_UNDEFINED);
    if (val == NULL) {
        JS_FreeCString(ctx, name);
        return JS_EXCEPTION;
    }
    old = pf_attr_get(w->node, name, &old_len);
    if (old == NULL || old_len != len || memcmp(old, val, len) != 0) {
        st = pf_attr_set(w->node, name, val, len);
        pf_mark_dirty(pg);
    }
    is_src = pf_ieq_n(name, strlen(name), "src");
    JS_FreeCString(ctx, name);
    JS_FreeCString(ctx, val);
    if (st != PF_DOM_OK)
        return pf_throw_dom(ctx, st, "setAttribute");
    if (is_src && pf_script_inserted(ctx, pg, w) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

/* [name0, value0, name1, value1, ...] */
PF_NATIVE(pf_n_attr_list)
{
    PfNode *n = pf_this_node(ctx, this_val);
    PfAttr *a;
    const char *s;
    size_t len;
    unsigned idx = 0;
    JSValue arr;

    (void)argc; (void)argv; (void)magic;
    if (n == NULL)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (a = pf_attr_first(n); a != NULL; a = pf_attr_next(a)) {
        s = pf_attr_name(a, &len);
        if (JS_SetPropertyUint32(ctx, arr, idx++,
                                 JS_NewStringLen(ctx, s ? s : "", len)) < 0)
            goto fail;
        s = pf_attr_value(a, &len);
        if (JS_SetPropertyUint32(ctx, arr, idx++,
                                 JS_NewStringLen(ctx, s ? s : "", len)) < 0)
            goto fail;
    }
    return arr;
fail:
    JS_FreeValue(ctx, arr);
    return JS_EXCEPTION;
}

/* ------------------------------------------------------------------ */
/* natives: changing the tree                                          */

/* After 'w' was inserted somewhere: fix the wrapper links and start
 * scripts. Returns 0 or -1 (exception pending). */
static int pf_after_insert(JSContext *ctx, PfJsPage *pg, PfWrap *w,
                           PfVec *scripts)
{
    PfWrap *sw;
    int r;
    int i;

    pf_mark_dirty(pg);
    if (pf_node_type(w->node) == PF_NODE_FRAGMENT)
        r = pf_sync_kids(ctx, pg, w);      /* its children moved, not it */
    else
        r = pf_relink(ctx, pg, w);
    /* the scripts that came in with it (itself, or anywhere inside) */
    for (i = 0; i < scripts->n && r == 0; i++) {
        sw = (PfWrap *)JS_GetOpaque(scripts->v[i], pf_node_class);
        if (sw != NULL)
            r = pf_script_inserted(ctx, pg, sw);
    }
    pf_vec_free(ctx, scripts);
    return r;
}

/*
 * 0 appendChild(child)         1 insertBefore(child, ref)
 * 2 removeChild(child)         3 replaceChild(new, old)
 * 4 remove()
 */
PF_NATIVE(pf_n_tree)
{
    PfJsPage *pg = pf_page(ctx);
    PfWrap *w = pf_this_wrap(ctx, this_val);
    PfWrap *a = NULL;
    PfWrap *b = NULL;
    PfDomStatus st;
    PfVec scripts;

    memset(&scripts, 0, sizeof(scripts));
    if (w == NULL)
        return JS_EXCEPTION;
    if (magic != 4) {
        a = (PfWrap *)JS_GetOpaque((argc > 0) ? argv[0] : JS_UNDEFINED,
                                   pf_node_class);
        if (a == NULL)
            return JS_ThrowTypeError(ctx, "argument 1 is not a Node");
    }
    if (magic == 0 || magic == 1 || magic == 3)
        pf_collect_scripts(ctx, pg, a->node, &scripts);
    switch (magic) {
    case 0:
        st = pf_node_append_child(w->node, a->node);
        if (st != PF_DOM_OK) {
            pf_vec_free(ctx, &scripts);
            return pf_throw_dom(ctx, st, "appendChild");
        }
        if (pf_after_insert(ctx, pg, a, &scripts) < 0)
            return JS_EXCEPTION;
        return JS_DupValue(ctx, argv[0]);
    case 1:
        if (argc > 1 && !JS_IsNull(argv[1]) && !JS_IsUndefined(argv[1])) {
            b = (PfWrap *)JS_GetOpaque(argv[1], pf_node_class);
            if (b == NULL) {
                pf_vec_free(ctx, &scripts);
                return JS_ThrowTypeError(ctx, "argument 2 is not a Node");
            }
        }
        if (b == a)                  /* insert before itself: stays put */
            st = pf_node_insert_before(w->node, a->node,
                                       pf_node_next_sibling(a->node));
        else
            st = pf_node_insert_before(w->node, a->node,
                                       (b != NULL) ? b->node : NULL);
        if (st != PF_DOM_OK) {
            pf_vec_free(ctx, &scripts);
            return pf_throw_dom(ctx, st, "insertBefore");
        }
        if (pf_after_insert(ctx, pg, a, &scripts) < 0)
            return JS_EXCEPTION;
        return JS_DupValue(ctx, argv[0]);
    case 2:
        st = pf_node_remove_child(w->node, a->node);
        if (st != PF_DOM_OK)
            return pf_throw_dom(ctx, st, "removeChild");
        pf_mark_dirty(pg);
        if (pf_relink(ctx, pg, a) < 0)
            return JS_EXCEPTION;
        return JS_DupValue(ctx, argv[0]);
    case 3:
        b = (PfWrap *)JS_GetOpaque((argc > 1) ? argv[1] : JS_UNDEFINED,
                                   pf_node_class);
        if (b == NULL || pf_node_parent(b->node) != w->node || a == b) {
            pf_vec_free(ctx, &scripts);
            if (b == NULL)
                return JS_ThrowTypeError(ctx, "argument 2 is not a Node");
            if (a == b)
                return JS_DupValue(ctx, argv[1]);
            return pf_throw_dom(ctx, PF_DOM_ERR_NOT_FOUND, "replaceChild");
        }
        st = pf_node_insert_before(w->node, a->node, b->node);
        if (st != PF_DOM_OK) {
            pf_vec_free(ctx, &scripts);
            return pf_throw_dom(ctx, st, "replaceChild");
        }
        st = pf_node_remove_child(w->node, b->node);
        pf_mark_dirty(pg);
        if (pf_relink(ctx, pg, b) < 0) {
            pf_vec_free(ctx, &scripts);
            return JS_EXCEPTION;
        }
        if (pf_after_insert(ctx, pg, a, &scripts) < 0)
            return JS_EXCEPTION;
        if (st != PF_DOM_OK)
            return pf_throw_dom(ctx, st, "replaceChild");
        return JS_DupValue(ctx, argv[1]);
    default:
        if (pf_node_parent(w->node) != NULL) {
            pf_node_remove(w->node);
            pf_mark_dirty(pg);
            if (pf_relink(ctx, pg, w) < 0)
                return JS_EXCEPTION;
        }
        return JS_UNDEFINED;
    }
}

PF_NATIVE(pf_n_clone)
{
    PfJsPage *pg = pf_page(ctx);
    PfNode *n = pf_this_node(ctx, this_val);
    PfNode *c;
    int deep;

    (void)magic;
    if (n == NULL)
        return JS_EXCEPTION;
    deep = (argc > 0) ? JS_ToBool(ctx, argv[0]) : 0;
    if (deep < 0)
        return JS_EXCEPTION;
    c = pf_node_clone(n, deep);
    if (c == NULL)
        return JS_ThrowTypeError(ctx, "cloneNode: cannot clone this node");
    return pf_wrap(ctx, pg, c);
}

PF_NATIVE(pf_n_contains)
{
    PfNode *n = pf_this_node(ctx, this_val);
    PfWrap *o;
    PfNode *c;

    (void)magic;
    if (n == NULL)
        return JS_EXCEPTION;
    o = (PfWrap *)JS_GetOpaque((argc > 0) ? argv[0] : JS_UNDEFINED,
                               pf_node_class);
    if (o == NULL)
        return JS_FALSE;
    for (c = o->node; c != NULL; c = pf_node_parent(c)) {
        if (c == n)
            return JS_TRUE;
    }
    return JS_FALSE;
}

/* ------------------------------------------------------------------ */
/* natives: document                                                   */

/* 0 createElement 1 createTextNode 2 createComment 3 createDocumentFragment
 * 4 getElementById */
PF_NATIVE(pf_n_doc)
{
    PfJsPage *pg = pf_page(ctx);
    const char *s = NULL;
    size_t len = 0;
    PfNode *n = NULL;
    PfWrap *w;
    JSValue v;

    (void)this_val;
    if (magic != 3) {
        s = JS_ToCStringLen(ctx, &len, (argc > 0) ? argv[0] : JS_UNDEFINED);
        if (s == NULL)
            return JS_EXCEPTION;
    }
    switch (magic) {
    case 0: n = pf_dom_create_element(pg->doc, s); break;
    case 1: n = pf_dom_create_text(pg->doc, s, len); break;
    case 2: n = pf_dom_create_comment(pg->doc, s, len); break;
    case 3: n = pf_dom_create_fragment(pg->doc); break;
    default: n = pf_dom_get_element_by_id(pg->doc, s); break;
    }
    if (s != NULL)
        JS_FreeCString(ctx, s);
    if (n == NULL) {
        if (magic == 4)
            return JS_NULL;
        if (magic == 0)
            return pf_throw_dom(ctx, PF_DOM_ERR_ARG, "createElement");
        return JS_ThrowOutOfMemory(ctx);
    }
    v = pf_wrap(ctx, pg, n);
    if (magic == 0 && !JS_IsException(v) && pf_node_is(n, "script")) {
        w = pf_wrap_of(pg, n);
        if (w != NULL && !(w->flags & PF_W_SCRIPTABLE)) {
            w->flags |= PF_W_SCRIPTABLE;
            pg->scriptable++;
        }
    }
    return v;
}

/* 0 document 1 documentElement 2 head 3 body 4 currentScript */
PF_NATIVE(pf_n_doc_part)
{
    PfJsPage *pg = pf_page(ctx);

    (void)this_val; (void)argc; (void)argv;
    switch (magic) {
    case 0: return pf_wrap(ctx, pg, pf_dom_document(pg->doc));
    case 1: return pf_wrap(ctx, pg, pf_dom_root(pg->doc));
    case 2: return pf_wrap(ctx, pg, pf_dom_head(pg->doc));
    case 3: return pf_wrap(ctx, pg, pf_dom_body(pg->doc));
    default: return JS_DupValue(ctx, pg->current_script);
    }
}

/* 0 getElementsByTagName 1 querySelector 2 querySelectorAll 3 matches */
PF_NATIVE(pf_n_query)
{
    PfJsPage *pg = pf_page(ctx);
    PfNode *n = pf_this_node(ctx, this_val);
    const char *s;
    PfNode *one = NULL;
    PfNodeList *list = NULL;
    PfDomStatus st = PF_DOM_OK;
    int m = 0;

    if (n == NULL)
        return JS_EXCEPTION;
    s = JS_ToCString(ctx, (argc > 0) ? argv[0] : JS_UNDEFINED);
    if (s == NULL)
        return JS_EXCEPTION;
    switch (magic) {
    case 0: list = pf_node_get_elements_by_tag(n, s); break;
    case 1: st = pf_node_query_selector(n, s, &one); break;
    case 2: st = pf_node_query_selector_all(n, s, &list); break;
    default: st = pf_node_matches(n, s, &m); break;
    }
    JS_FreeCString(ctx, s);
    if (st != PF_DOM_OK) {
        if (list != NULL)
            pf_nodelist_free(list);
        return pf_throw_dom(ctx, st, "selector");
    }
    switch (magic) {
    case 0:
    case 2: return pf_list_to_array(ctx, pg, list);
    case 1: return pf_wrap(ctx, pg, one);
    default: return JS_NewBool(ctx, m);
    }
}

/* ------------------------------------------------------------------ */
/* natives: page and host                                              */

PF_NATIVE(pf_n_set_protos)
{
    PfJsPage *pg = pf_page(ctx);
    int i;

    (void)this_val; (void)magic;
    for (i = 0; i < PF_PROTO_COUNT && i < argc; i++) {
        JS_FreeValue(ctx, pg->protos[i]);
        pg->protos[i] = JS_DupValue(ctx, argv[i]);
    }
    return JS_UNDEFINED;
}

PF_NATIVE(pf_n_mark_dirty)
{
    (void)this_val; (void)argc; (void)argv; (void)magic;
    pf_mark_dirty(pf_page(ctx));
    return JS_UNDEFINED;
}

PF_NATIVE(pf_n_console_error)
{
    PfJsPage *pg = pf_page(ctx);
    const char *s;
    size_t len;

    (void)this_val; (void)magic;
    s = JS_ToCStringLen(ctx, &len, (argc > 0) ? argv[0] : JS_UNDEFINED);
    if (s == NULL)
        return JS_EXCEPTION;
    pf_js_console(pg->js, magic, s, len);
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

/* Convert up to 3 string arguments; NULL/undefined become NULL pointers.
 * Returns 0 or -1 (exception). pf_strs_free() releases them. */
static int pf_strs(JSContext *ctx, int argc, JSValueConst *argv, int want,
                   const char **out)
{
    int i;
    for (i = 0; i < want; i++)
        out[i] = NULL;
    for (i = 0; i < want && i < argc; i++) {
        if (JS_IsNull(argv[i]) || JS_IsUndefined(argv[i]))
            continue;
        out[i] = JS_ToCString(ctx, argv[i]);
        if (out[i] == NULL) {
            while (i-- > 0) {
                if (out[i] != NULL)
                    JS_FreeCString(ctx, out[i]);
            }
            return -1;
        }
    }
    return 0;
}

static void pf_strs_free(JSContext *ctx, int want, const char **s)
{
    int i;
    for (i = 0; i < want; i++) {
        if (s[i] != NULL)
            JS_FreeCString(ctx, s[i]);
    }
}

/*
 * Host services with string arguments:
 * 0 navigate(url, replace)      1 cookieGet(url)      2 cookieSet(url, str)
 * 3 storageLoad(origin, kind)   4 storageSave(origin, kind, data)
 * 5 alert(msg)   6 confirm(msg)   7 prompt(msg, default)
 * 8 historyGo(delta)
 */
PF_NATIVE(pf_n_host)
{
    PfJsPage *pg = pf_page(ctx);
    const PfJsdomHost *h = &pg->cfg.host;
    const char *s[3];
    const char *r = NULL;
    JSValue v = JS_UNDEFINED;
    double t0;
    int num = 0;

    (void)this_val;
    if (magic == 8) {
        if (argc > 0 && JS_ToInt32(ctx, &num, argv[0]) < 0)
            return JS_EXCEPTION;
        if (h->history_go != NULL)
            h->history_go(h->ctx, num);
        return JS_UNDEFINED;
    }
    if (magic == 0 || magic == 3 || magic == 4) {
        if (argc > 1 && JS_ToInt32(ctx, &num, argv[1]) < 0)
            return JS_EXCEPTION;
        if (pf_strs(ctx, 1, argv, 1, s) < 0)
            return JS_EXCEPTION;
        s[1] = NULL;
        s[2] = NULL;
        if (magic == 4 && argc > 2) {
            s[2] = JS_ToCString(ctx, argv[2]);
            if (s[2] == NULL) {
                pf_strs_free(ctx, 1, s);
                return JS_EXCEPTION;
            }
        }
    } else if (pf_strs(ctx, argc, argv, 3, s) < 0) {
        return JS_EXCEPTION;
    }
    t0 = pf_js_now_ms();
    switch (magic) {
    case 0:   /* navigation: same URL rules as requests, decided here */
        if (h->navigate != NULL && s[0] != NULL) {
            char *canon = NULL;
            int kind = pf_url_canon(s[0], &canon, NULL);
            if (kind == PF_URL_HTTP ||
                (kind == PF_URL_FILE && pg->page_kind == PF_URL_FILE &&
                 (pg->cfg.flags & PF_JSDOM_ALLOW_FILE_ACCESS))) {
                /* requests drop the fragment; a navigation keeps it
                   (percent-encoded like the rest, via the canonicaliser) */
                const char *frag = strchr(s[0], '#');
                char *full = NULL;
                if (frag != NULL && frag[1] != '\0') {
                    char *tmp = NULL, *fc = NULL;
                    size_t fl = strlen(frag);
                    tmp = (char *)malloc(fl + 16);
                    if (tmp != NULL) {
                        memcpy(tmp, "http://x/?", 10);
                        memcpy(tmp + 10, frag + 1, fl);   /* incl. NUL */
                        if (pf_url_canon(tmp, &fc, NULL) == PF_URL_HTTP &&
                            fc != NULL && strlen(fc) > 10) {
                            size_t cl = strlen(canon), el = strlen(fc + 10);
                            full = (char *)malloc(cl + el + 2);
                            if (full != NULL) {
                                memcpy(full, canon, cl);
                                full[cl] = '#';
                                memcpy(full + cl + 1, fc + 10, el + 1);
                            }
                        }
                        free(fc);
                        free(tmp);
                    }
                }
                h->navigate(h->ctx, full != NULL ? full : canon, num != 0);
                free(full);
            }
            else
                {
                static const char msg[] = "navigation refused: not a valid http(s) URL";
                pf_js_console(pg->js, 1, msg, sizeof(msg) - 1);
            }
            free(canon);
        }
        break;
    case 1:
        if (h->cookie_get != NULL)
            r = h->cookie_get(h->ctx, s[0] ? s[0] : "");
        v = JS_NewString(ctx, (r != NULL) ? r : "");
        break;
    case 2:
        if (h->cookie_set != NULL && s[1] != NULL)
            h->cookie_set(h->ctx, s[0] ? s[0] : "", s[1]);
        break;
    case 3:
        /* storage belongs to the origin as C sees it; a page without a
           real origin (file:, about:) keeps its storage in memory only */
        if (h->storage_load != NULL && pg->page_kind == PF_URL_HTTP)
            r = h->storage_load(h->ctx, pg->origin, num);
        v = (r != NULL) ? JS_NewString(ctx, r) : JS_NULL;
        break;
    case 4:
        if (h->storage_save != NULL && s[2] != NULL &&
            pg->page_kind == PF_URL_HTTP)
            h->storage_save(h->ctx, pg->origin, num, s[2], strlen(s[2]));
        break;
    case 5:
        if (h->alert != NULL)
            h->alert(h->ctx, s[0] ? s[0] : "");
        break;
    case 6:
        v = JS_NewBool(ctx, h->confirm != NULL &&
                            h->confirm(h->ctx, s[0] ? s[0] : "") != 0);
        break;
    default:
        if (h->prompt != NULL)
            r = h->prompt(h->ctx, s[0] ? s[0] : "", s[1] ? s[1] : "");
        v = (r != NULL) ? JS_NewString(ctx, r) : JS_NULL;
        break;
    }
    /* time the user spent looking at a dialog is not the script's */
    if (magic >= 5)
        pf_js_extend_deadline(pg->js, pf_js_now_ms() - t0);
    pf_strs_free(ctx, 3, s);
    return v;
}

/* form.submit(): this = form, argv[0] = submitter or null */
PF_NATIVE(pf_n_submit_form)
{
    PfJsPage *pg = pf_page(ctx);
    PfNode *form = pf_this_node(ctx, this_val);
    PfWrap *sub;

    (void)magic;
    if (form == NULL)
        return JS_EXCEPTION;
    sub = (PfWrap *)JS_GetOpaque((argc > 0) ? argv[0] : JS_UNDEFINED,
                                 pf_node_class);
    if (pg->cfg.host.submit != NULL)
        pg->cfg.host.submit(pg->cfg.host.ctx, form,
                            (sub != NULL) ? sub->node : NULL);
    return JS_UNDEFINED;
}

/* ------------------------------------------------------------------ */
/* network                                                             */

static void pf_net_free(PfNetReq *r)
{
    free(r->headers);
    free(r->body);
    free(r->error);
    free(r);
}

static PfNetReq *pf_net_find(PfJsPage *pg, int id)
{
    PfNetReq *r;
    for (r = pg->net; r != NULL; r = r->next) {
        if (r->id == id)
            return r;
    }
    return NULL;
}

static void pf_net_remove(PfJsPage *pg, PfNetReq *r)
{
    PfNetReq **pp;
    for (pp = &pg->net; *pp != NULL; pp = &(*pp)->next) {
        if (*pp == r) {
            *pp = r->next;
            break;
        }
    }
}

/*
 * netSend(method, url, headers, body|null, binary)
 * Returns the request id, or a string saying why the request was refused.
 * The URL is checked and the same-origin decision made here, not in script.
 */
PF_NATIVE(pf_n_net_send)
{
    PfJsPage *pg = pf_page(ctx);
    PfJsdomRequest req;
    PfNetReq *r;
    const char *s[4];
    const char *why = NULL;
    char *url = NULL;
    char *origin = NULL;
    size_t body_len = 0;
    int same = 0;
    int kind;
    int id;

    (void)this_val; (void)magic;
    if (argc < 5)
        return JS_ThrowTypeError(ctx, "netSend: bad call");
    if (pf_strs(ctx, argc, argv, 3, s) < 0)
        return JS_EXCEPTION;
    s[3] = NULL;
    if (!JS_IsNull(argv[3]) && !JS_IsUndefined(argv[3])) {
        s[3] = JS_ToCStringLen(ctx, &body_len, argv[3]);
        if (s[3] == NULL) {
            pf_strs_free(ctx, 3, s);
            return JS_EXCEPTION;
        }
    }

    kind = pf_url_canon(s[1] ? s[1] : "", &url, &origin);
    if (kind == PF_URL_BAD) {
        why = "invalid URL";
    } else if (kind == PF_URL_OTHER) {
        why = "unsupported URL scheme";
    } else if (kind == PF_URL_FILE) {
        /* local files: only for a local page, and only if the host said so */
        if (pg->page_kind != PF_URL_FILE ||
            !(pg->cfg.flags & PF_JSDOM_ALLOW_FILE_ACCESS))
            why = "file access blocked";
    } else {
        same = pg->page_kind == PF_URL_HTTP &&
               strcmp(origin, pg->origin) == 0;
        if (!same && !(pg->cfg.flags & PF_JSDOM_ALLOW_CROSS_ORIGIN))
            why = "cross-origin request blocked";
    }
    if (why != NULL) {
        free(url);
        free(origin);
        pf_strs_free(ctx, 4, s);
        return JS_NewString(ctx, why);
    }

    r = (PfNetReq *)calloc(1, sizeof(*r));
    if (r == NULL) {
        free(url);
        free(origin);
        pf_strs_free(ctx, 4, s);
        return JS_ThrowOutOfMemory(ctx);
    }
    id = pg->next_net_id++;
    if (pg->next_net_id <= 0)
        pg->next_net_id = 1;
    r->id = id;
    r->binary = JS_ToBool(ctx, argv[4]) > 0;
    r->next = pg->net;
    pg->net = r;

    if (pg->cfg.host.net_request == NULL) {
        r->done = 1;
        r->seq = pg->net_seq++;
        r->error = pf_strdup("no network");
    } else {
        req.method = s[0] ? s[0] : "GET";
        req.url = url;
        req.headers = s[2] ? s[2] : "";
        req.body = s[3];
        req.body_len = body_len;
        req.origin = pg->origin;
        req.same_origin = same;
        pg->cfg.host.net_request(pg->cfg.host.ctx, id, &req);
    }
    free(url);
    free(origin);
    pf_strs_free(ctx, 4, s);
    return JS_NewInt32(ctx, id);
}

PF_NATIVE(pf_n_net_cancel)
{
    PfJsPage *pg = pf_page(ctx);
    PfNetReq *r;
    int id = 0;

    (void)this_val; (void)magic;
    if (argc < 1 || JS_ToInt32(ctx, &id, argv[0]) < 0)
        return JS_EXCEPTION;
    r = pf_net_find(pg, id);
    if (r != NULL) {
        pf_net_remove(pg, r);
        if (!r->done && pg->cfg.host.net_cancel != NULL)
            pg->cfg.host.net_cancel(pg->cfg.host.ctx, id);
        pf_net_free(r);
    }
    return JS_UNDEFINED;
}

/* A copy of a response's header lines without Set-Cookie / Set-Cookie2:
 * scripts must never see them (fetch and XHR hide them in browsers too, and
 * they would expose HttpOnly cookies). */
static char *pf_strip_set_cookie(const char *h)
{
    size_t n = strlen(h);
    char *out = (char *)malloc(n + 1), *o;
    const char *p = h, *e, *nx;
    static const char *const drop[2] = { "set-cookie:", "set-cookie2:" };
    size_t k, j, dl;
    int skip;

    if (out == NULL)
        return NULL;
    o = out;
    while (*p != '\0') {
        e = strchr(p, '\n');
        nx = (e != NULL) ? e + 1 : p + strlen(p);
        skip = 0;
        for (k = 0; k < 2 && !skip; k++) {
            dl = strlen(drop[k]);
            for (j = 0; j < dl && p + j < nx; j++) {
                char c = p[j];
                if (c >= 'A' && c <= 'Z')
                    c = (char)(c - 'A' + 'a');
                if (c != drop[k][j])
                    break;
            }
            /* "Set-Cookie :" (space before the colon) counts too */
            if (j == dl - 1 && p + j < nx) {
                const char *q = p + j;
                while (q < nx && (*q == ' ' || *q == '\t'))
                    q++;
                if (q < nx && *q == ':')
                    j = dl;
            }
            if (j == dl)
                skip = 1;
        }
        if (!skip) {
            memcpy(o, p, (size_t)(nx - p));
            o += nx - p;
        }
        p = nx;
    }
    *o = '\0';
    return out;
}

void pf_jsdom_net_done(PfJsPage *pg, int id, int status, const char *headers,
                       const char *body, size_t len, const char *error)
{
    PfNetReq *r;

    if (pg == NULL || pg->closing)
        return;
    r = pf_net_find(pg, id);
    if (r == NULL || r->done)
        return;
    r->done = 1;
    r->seq = pg->net_seq++;
    if (error == NULL && body != NULL && len > PF_MAX_BLOB)
        error = "response too large";
    if (error == NULL) {
        r->status = status;
        r->headers = pf_strip_set_cookie((headers != NULL) ? headers : "");
        r->body = pf_memdup0((body != NULL) ? body : "",
                             (body != NULL) ? len : 0);
        r->body_len = (body != NULL) ? len : 0;
        if (r->headers == NULL || r->body == NULL)
            error = "out of memory";
    }
    if (error != NULL) {
        r->error = pf_strdup(error);
        if (r->error == NULL)
            r->error = pf_strdup("error");
    }
}

/* Hand finished requests to their scripts, oldest first. */
static int pf_net_deliver(PfJsPage *pg)
{
    JSContext *ctx = pg->ctx;
    PfNetReq *r;
    PfNetReq *best;
    JSValue argv[5];
    int n = 0;
    int i;

    for (;;) {
        best = NULL;
        for (r = pg->net; r != NULL; r = r->next) {
            if (r->done && (best == NULL || r->seq < best->seq))
                best = r;
        }
        if (best == NULL)
            break;
        pf_net_remove(pg, best);
        argv[0] = JS_NewInt32(ctx, best->id);
        argv[1] = JS_NewInt32(ctx, best->status);
        if (best->error != NULL) {
            argv[2] = JS_NewString(ctx, "");
            argv[3] = JS_NULL;
            argv[4] = JS_NewString(ctx, best->error);
        } else {
            argv[2] = JS_NewString(ctx, best->headers);
            argv[3] = best->binary
                ? JS_NewArrayBufferCopy(ctx, (const uint8_t *)best->body,
                                        best->body_len)
                : JS_NewStringLen(ctx, best->body, best->body_len);
            argv[4] = JS_NULL;
        }
        if (JS_IsException(argv[2]) || JS_IsException(argv[3]) ||
            JS_IsException(argv[4])) {
            /* no memory for the response: report it as a failed request */
            JS_FreeValue(ctx, JS_GetException(ctx));
            for (i = 2; i < 5; i++) {
                JS_FreeValue(ctx, argv[i]);
                argv[i] = JS_NULL;
            }
            argv[2] = JS_NewString(ctx, "");
            argv[4] = JS_NewString(ctx, "out of memory");
            if (JS_IsException(argv[2]) || JS_IsException(argv[4])) {
                JS_FreeValue(ctx, JS_GetException(ctx));
                argv[2] = argv[4] = JS_NULL;
            }
        }
        pf_host_hook(pg, PF_H_NET, 5, argv, NULL);
        for (i = 0; i < 5; i++)
            JS_FreeValue(ctx, argv[i]);
        pf_net_free(best);
        n++;
    }
    return n;
}

int pf_jsdom_net_pending(PfJsPage *pg)
{
    PfNetReq *r;
    int n = 0;
    if (pg == NULL)
        return 0;
    for (r = pg->net; r != NULL; r = r->next)
        n++;
    return n;
}

/* ------------------------------------------------------------------ */
/* setup                                                               */

typedef struct PfNativeDef {
    const char *name;
    JSCFunctionMagic *fn;
    int nargs;
    int magic;
} PfNativeDef;

static const PfNativeDef pf_natives[] = {
    { "parentNode", pf_n_nav, 0, 0 },
    { "firstChild", pf_n_nav, 0, 1 },
    { "lastChild", pf_n_nav, 0, 2 },
    { "nextSibling", pf_n_nav, 0, 3 },
    { "previousSibling", pf_n_nav, 0, 4 },
    { "parentElement", pf_n_nav, 0, 5 },
    { "firstElementChild", pf_n_nav, 0, 6 },
    { "lastElementChild", pf_n_nav, 0, 7 },
    { "nextElementSibling", pf_n_nav, 0, 8 },
    { "previousElementSibling", pf_n_nav, 0, 9 },
    { "ownerDocument", pf_n_nav, 0, 10 },
    { "nodeType", pf_n_info, 0, 0 },
    { "nodeName", pf_n_info, 0, 1 },
    { "localName", pf_n_info, 0, 2 },
    { "isConnected", pf_n_info, 0, 3 },
    { "childElementCount", pf_n_info, 0, 4 },
    { "hasChildNodes", pf_n_info, 0, 5 },
    { "childNodes", pf_n_kids, 0, 0 },
    { "children", pf_n_kids, 0, 1 },
    { "getText", pf_n_text_get, 0, 0 },
    { "getData", pf_n_text_get, 0, 1 },
    { "setText", pf_n_text_set, 1, 0 },
    { "setData", pf_n_text_set, 1, 1 },
    { "getInner", pf_n_html_get, 0, 0 },
    { "getOuter", pf_n_html_get, 0, 1 },
    { "setInner", pf_n_html_set, 1, 0 },
    { "getAttribute", pf_n_attr, 1, 0 },
    { "hasAttribute", pf_n_attr, 1, 1 },
    { "removeAttribute", pf_n_attr, 1, 2 },
    { "setAttribute", pf_n_attr_set, 2, 0 },
    { "attrList", pf_n_attr_list, 0, 0 },
    { "appendChild", pf_n_tree, 1, 0 },
    { "insertBefore", pf_n_tree, 2, 1 },
    { "removeChild", pf_n_tree, 1, 2 },
    { "replaceChild", pf_n_tree, 2, 3 },
    { "remove", pf_n_tree, 0, 4 },
    { "cloneNode", pf_n_clone, 1, 0 },
    { "contains", pf_n_contains, 1, 0 },
    { "createElement", pf_n_doc, 1, 0 },
    { "createTextNode", pf_n_doc, 1, 1 },
    { "createComment", pf_n_doc, 1, 2 },
    { "createDocumentFragment", pf_n_doc, 0, 3 },
    { "getElementById", pf_n_doc, 1, 4 },
    { "document", pf_n_doc_part, 0, 0 },
    { "documentElement", pf_n_doc_part, 0, 1 },
    { "head", pf_n_doc_part, 0, 2 },
    { "body", pf_n_doc_part, 0, 3 },
    { "currentScript", pf_n_doc_part, 0, 4 },
    { "byTag", pf_n_query, 1, 0 },
    { "querySelector", pf_n_query, 1, 1 },
    { "querySelectorAll", pf_n_query, 1, 2 },
    { "matches", pf_n_query, 1, 3 },
    { "setProtos", pf_n_set_protos, 7, 0 },
    { "markDirty", pf_n_mark_dirty, 0, 0 },
    { "consoleError", pf_n_console_error, 1, PF_JS_CONSOLE_ERROR },
    { "consoleWarn", pf_n_console_error, 1, PF_JS_CONSOLE_WARN },
    { "navigate", pf_n_host, 2, 0 },
    { "cookieGet", pf_n_host, 1, 1 },
    { "cookieSet", pf_n_host, 2, 2 },
    { "storageLoad", pf_n_host, 2, 3 },
    { "storageSave", pf_n_host, 3, 4 },
    { "alert", pf_n_host, 1, 5 },
    { "confirm", pf_n_host, 1, 6 },
    { "prompt", pf_n_host, 2, 7 },
    { "historyGo", pf_n_host, 1, 8 },
    { "submitForm", pf_n_submit_form, 1, 0 },
    { "netSend", pf_n_net_send, 5, 0 },
    { "netCancel", pf_n_net_cancel, 1, 0 },
    { NULL, NULL, 0, 0 }
};

static void pf_console_tramp(void *vctx, int level, const char *msg,
                             size_t len)
{
    PfJsPage *pg = (PfJsPage *)vctx;
    if (level == PF_JS_CONSOLE_ERROR && len >= 8 &&
        memcmp(msg, "Uncaught", 8) == 0)
        pg->errors++;
    if (pg->cfg.host.console != NULL)
        pg->cfg.host.console(pg->cfg.host.ctx, level, msg, len);
}

/* Evaluate the prelude; the result is its one function. */
static JSValue pf_prelude_function(JSContext *ctx)
{
    JSValue code;
    uint8_t *buf;
    unsigned char *copy;
    size_t len = 0;

    if (pf_prelude_code != NULL) {
        code = JS_ReadObject(ctx, pf_prelude_code, pf_prelude_code_len,
                             JS_READ_OBJ_BYTECODE);
        if (!JS_IsException(code))
            return JS_EvalFunction(ctx, code);
        JS_FreeValue(ctx, JS_GetException(ctx));   /* fall back to source */
    }
    code = JS_Eval(ctx, (const char *)pf_jsdom_prelude,
                   sizeof(pf_jsdom_prelude) - 1, "<pocketfox-dom>",
                   JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(code))
        return code;
    if (pf_prelude_code == NULL) {
        buf = JS_WriteObject(ctx, &len, code, JS_WRITE_OBJ_BYTECODE);
        if (buf != NULL) {
            copy = (unsigned char *)malloc(len);
            if (copy != NULL) {
                memcpy(copy, buf, len);
                pf_prelude_code_len = len;
                pf_prelude_code = copy;
            }
            js_free(ctx, buf);
        } else {
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
    }
    return JS_EvalFunction(ctx, code);
}

/* Build the native object, run the prelude, keep its hooks. 0 or -1. */
static int pf_setup(PfJsPage *pg)
{
    JSContext *ctx = pg->ctx;
    JSValue nobj;
    JSValue fn = JS_UNDEFINED;
    JSValue hooks = JS_UNDEFINED;
    JSValue argv[2];
    JSValue f;
    const PfNativeDef *d;
    int r = 0;
    int i;

    nobj = JS_NewObject(ctx);
    if (JS_IsException(nobj))
        return -1;
    for (d = pf_natives; d->name != NULL; d++) {
        f = JS_NewCFunctionMagic(ctx, d->fn, d->name, d->nargs,
                                 JS_CFUNC_generic_magic, d->magic);
        if (JS_IsException(f) || JS_SetPropertyStr(ctx, nobj, d->name, f) < 0)
            r = -1;
    }
    if (JS_SetPropertyStr(ctx, nobj, "baseUrl",
                          JS_NewString(ctx, pg->base_url)) < 0 ||
        JS_SetPropertyStr(ctx, nobj, "userAgent",
                          JS_NewString(ctx, pg->user_agent)) < 0 ||
        JS_SetPropertyStr(ctx, nobj, "origin",
                          JS_NewString(ctx, pg->origin)) < 0 ||
        JS_SetPropertyStr(ctx, nobj, "viewW",
                          JS_NewInt32(ctx, pg->cfg.viewport_w)) < 0 ||
        JS_SetPropertyStr(ctx, nobj, "viewH",
                          JS_NewInt32(ctx, pg->cfg.viewport_h)) < 0)
        r = -1;

    if (r == 0)
        fn = pf_prelude_function(ctx);
    if (JS_IsException(fn))
        r = -1;
    if (r == 0) {
        argv[0] = nobj;
        argv[1] = JS_GetGlobalObject(ctx);
        hooks = JS_Call(ctx, fn, JS_UNDEFINED, 2, argv);
        JS_FreeValue(ctx, argv[1]);
        if (JS_IsException(hooks))
            r = -1;
    }
    if (r == 0) {
        for (i = 0; i < PF_H_COUNT; i++) {
            pg->hooks[i] = JS_GetPropertyStr(ctx, hooks, pf_hook_names[i]);
            if (!JS_IsFunction(ctx, pg->hooks[i]))
                r = -1;
        }
        pg->doc_obj = pf_wrap(ctx, pg, pf_dom_document(pg->doc));
        if (JS_IsException(pg->doc_obj)) {
            pg->doc_obj = JS_UNDEFINED;
            r = -1;
        }
    }
    if (r != 0) {
        /* an exception may be pending; show it, the page is unusable */
        if (JS_HasException(ctx))
            pf_js_report_error(pg->js);
    }
    JS_FreeValue(ctx, hooks);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, nobj);
    return r;
}

PfJsPage *pf_jsdom_new(PfDoc *doc, const char *base_url,
                       const PfJsdomConfig *cfg)
{
    PfJsPage *pg;
    JSRuntime *rt;
    int i;
    int r;

    if (doc == NULL)
        return NULL;
    pg = (PfJsPage *)calloc(1, sizeof(*pg));
    if (pg == NULL)
        return NULL;
    pg->doc = doc;
    if (cfg != NULL)
        pg->cfg = *cfg;
    if (pg->cfg.mem_limit == 0)
        pg->cfg.mem_limit = PF_DEFAULT_MEM;
    if (pg->cfg.max_ms == 0)
        pg->cfg.max_ms = PF_DEFAULT_MS;
    if (pg->cfg.viewport_w <= 0)
        pg->cfg.viewport_w = 1024;
    if (pg->cfg.viewport_h <= 0)
        pg->cfg.viewport_h = 768;
    pg->base_url = pf_strdup((base_url != NULL && *base_url != '\0')
                             ? base_url : "about:blank");
    pg->user_agent = pf_strdup((pg->cfg.user_agent != NULL)
                               ? pg->cfg.user_agent : "PocketFox");
    pg->cfg.user_agent = pg->user_agent;
    if (pg->base_url != NULL)
        pg->page_kind = pf_url_canon(pg->base_url, NULL, &pg->origin);
    if (pg->page_kind != PF_URL_HTTP) {
        /* file:, about:, data:, or something malformed: an opaque origin,
           the same as nothing else - not even another page like it */
        free(pg->origin);
        pg->origin = pf_strdup("null");
    }
    pg->next_net_id = 1;
    for (i = 0; i < PF_PROTO_COUNT; i++)
        pg->protos[i] = JS_NULL;
    for (i = 0; i < PF_H_COUNT; i++)
        pg->hooks[i] = JS_UNDEFINED;
    pg->doc_obj = JS_UNDEFINED;
    pg->current_script = JS_NULL;

    if (pg->base_url != NULL && pg->user_agent != NULL && pg->origin != NULL)
        pg->js = pf_js_new(pg->cfg.mem_limit, pg->cfg.max_ms);
    if (pg->js == NULL) {
        free(pg->base_url);
        free(pg->user_agent);
        free(pg->origin);
        free(pg);
        return NULL;
    }
    pg->ctx = (JSContext *)pf_js_engine_ctx(pg->js);
    rt = JS_GetRuntime(pg->ctx);
    pf_js_set_host(pg->js, pg);
    pf_js_set_console(pg->js, pf_console_tramp, pg);
    if (pg->cfg.stack_limit > 0)
        pf_js_set_stack_limit(pg->js, pg->cfg.stack_limit);
    JS_SetRuntimeOpaque(rt, pg);

    JS_NewClassID(&pf_node_class);
    r = 0;
    if (!JS_IsRegisteredClass(rt, pf_node_class))
        r = JS_NewClass(rt, pf_node_class, &pf_node_class_def);
    if (r == 0) {
        if (pf_js_begin(pg->js) == PF_JS_OK) {
            r = pf_setup(pg);
            pf_js_end(pg->js);
        } else {
            r = -1;
        }
    }
    if (r != 0) {
        pf_jsdom_free(pg);
        return NULL;
    }
    pg->dirty = pg->notify = 0;
    return pg;
}

void pf_jsdom_free(PfJsPage *pg)
{
    JSContext *ctx;
    PfNetReq *r;
    size_t k;
    int i;

    if (pg == NULL)
        return;
    pg->closing = 1;
    ctx = pg->ctx;

    while ((r = pg->net) != NULL) {
        pg->net = r->next;
        if (!r->done && pg->cfg.host.net_cancel != NULL)
            pg->cfg.host.net_cancel(pg->cfg.host.ctx, r->id);
        pf_net_free(r);
    }
    pf_vec_free(ctx, &pg->pending);
    for (i = 0; i < PF_H_COUNT; i++)
        JS_FreeValue(ctx, pg->hooks[i]);
    for (i = 0; i < PF_PROTO_COUNT; i++)
        JS_FreeValue(ctx, pg->protos[i]);
    JS_FreeValue(ctx, pg->doc_obj);
    JS_FreeValue(ctx, pg->current_script);
    /* frees the engine; every wrapper's finalizer clears its node's slot */
    pf_js_free(pg->js);
    for (k = 0; k < pg->doomed_n; k++) {
        if (pf_node_user(pg->doomed[k]) == (void *)&pg->doom_mark)
            pf_node_set_user(pg->doomed[k], NULL);
    }
    free(pg->doomed);
    free(pg->base_url);
    free(pg->user_agent);
    free(pg->origin);
    free(pg);
}

/* ------------------------------------------------------------------ */
/* host entry points                                                   */

int pf_jsdom_run_scripts(PfJsPage *pg)
{
    JSContext *ctx;
    PfVec defer;
    PfVec async;
    PfWrap *w;
    JSValue arg;
    int i;

    if (pg == NULL || pg->in_call || pg->ran)
        return 0;
    pg->ran = 1;
    ctx = pg->ctx;
    pg->in_call = 1;
    memset(&defer, 0, sizeof(defer));
    memset(&async, 0, sizeof(async));

    pf_scan_scripts(pg, &defer, &async);
    for (i = 0; i < defer.n; i++) {
        w = (PfWrap *)JS_GetOpaque(defer.v[i], pf_node_class);
        if (w != NULL)
            pf_exec_script(pg, defer.v[i], w->node);
        pf_scan_scripts(pg, NULL, NULL);
    }
    arg = JS_NewString(ctx, "interactive");
    pf_host_hook(pg, PF_H_READY, 1, &arg, NULL);
    JS_FreeValue(ctx, arg);

    for (i = 0; i < async.n; i++) {
        w = (PfWrap *)JS_GetOpaque(async.v[i], pf_node_class);
        if (w != NULL)
            pf_exec_script(pg, async.v[i], w->node);
    }
    pf_run_pending(pg);

    arg = JS_NewString(ctx, "complete");
    pf_host_hook(pg, PF_H_READY, 1, &arg, NULL);
    JS_FreeValue(ctx, arg);
    pf_run_pending(pg);

    pf_vec_free(ctx, &defer);
    pf_vec_free(ctx, &async);
    pg->in_call = 0;
    pf_flush(pg);
    return pg->scripts_run;
}

int pf_jsdom_pump(PfJsPage *pg)
{
    int n;
    if (pg == NULL || pg->in_call)
        return 0;
    pg->in_call = 1;
    n = pf_net_deliver(pg);
    n += pf_js_run_due(pg->js, pf_js_now_ms());
    n += pf_run_pending(pg);
    pg->in_call = 0;
    pf_flush(pg);
    return n;
}

double pf_jsdom_next_delay(PfJsPage *pg)
{
    PfNetReq *r;
    if (pg == NULL)
        return -1.0;
    if (pg->pending.n > 0)
        return 0.0;
    for (r = pg->net; r != NULL; r = r->next) {
        if (r->done)
            return 0.0;
    }
    return pf_js_next_timer_delay(pg->js);
}

/* click / submit / plain event share this */
static int pf_host_event(PfJsPage *pg, int hook, PfNode *node,
                         const char *type, unsigned flags)
{
    JSContext *ctx;
    JSValue argv[3];
    JSValue ret = JS_UNDEFINED;
    int ok = 1;
    int argc = 1;

    if (pg == NULL || pg->in_call)
        return 1;
    ctx = pg->ctx;
    pg->in_call = 1;
    argv[1] = argv[2] = JS_UNDEFINED;
    argv[0] = pf_wrap(ctx, pg, node);
    if (JS_IsException(argv[0])) {
        JS_FreeValue(ctx, JS_GetException(ctx));
    } else {
        if (type != NULL) {
            argv[1] = JS_NewString(ctx, type);
            argv[2] = JS_NewInt32(ctx, (int)flags);
            argc = 3;
        }
        if (JS_IsException(argv[1])) {
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else if (pf_host_hook(pg, hook, argc, argv, &ret) == 0) {
            ok = JS_ToBool(ctx, ret) != 0;
            JS_FreeValue(ctx, ret);
        }
        JS_FreeValue(ctx, argv[0]);
        JS_FreeValue(ctx, argv[1]);
    }
    pf_run_pending(pg);
    pg->in_call = 0;
    pf_flush(pg);
    return ok;
}

int pf_jsdom_click(PfJsPage *pg, PfNode *node)
{
    if (node == NULL)
        return 1;
    return pf_host_event(pg, PF_H_CLICK, node, NULL, 0);
}

int pf_jsdom_submit(PfJsPage *pg, PfNode *form)
{
    if (form == NULL)
        return 1;
    return pf_host_event(pg, PF_H_SUBMIT, form, NULL, 0);
}

int pf_jsdom_dispatch(PfJsPage *pg, PfNode *target, const char *type,
                      unsigned flags)
{
    if (type == NULL)
        return 1;
    return pf_host_event(pg, PF_H_EVENT, target, type, flags);
}

int pf_jsdom_eval(PfJsPage *pg, const char *src, size_t len,
                  const char *filename, char *err, size_t errsz)
{
    int rc;
    if (pg == NULL || pg->in_call) {
        if (err != NULL && errsz > 0)
            err[0] = '\0';
        return PF_JS_BUSY;
    }
    if (len > PF_MAX_BLOB) {
        if (err != NULL && errsz > 0)
            sprintf(err, "%.*s", (int)((errsz > 24) ? 24 : errsz - 1),
                    "Error: script too large");
        return PF_JS_ERROR;
    }
    pg->in_call = 1;
    rc = pf_js_eval(pg->js, src, len, filename, err, errsz);
    pf_run_pending(pg);
    pg->in_call = 0;
    pf_flush(pg);
    return rc;
}

int pf_jsdom_take_dirty(PfJsPage *pg)
{
    int d;
    if (pg == NULL)
        return 0;
    d = pg->dirty;
    pg->dirty = 0;
    return d;
}

unsigned long pf_jsdom_error_count(PfJsPage *pg)
{
    return (pg != NULL) ? pg->errors : 0;
}
