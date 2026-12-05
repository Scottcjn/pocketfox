/* SPDX-License-Identifier: MIT
 * pocketfox_render — HTML-to-text rendering for PocketFox. See header.
 *
 * Every read of the input is bounded by html_len: the body handed in is a
 * byte buffer from the network and is not trusted to be NUL-terminated.
 */
#include "pocketfox_render.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>    /* snprintf */
#include <strings.h>  /* strncasecmp */

/* ---- bounded input matching ------------------------------------------ */

/* Case-insensitive: does html[i..] start with lit? (tags) */
static int at(const char *html, size_t i, size_t len, const char *lit) {
    size_t n = strlen(lit);
    return i + n <= len && strncasecmp(html + i, lit, n) == 0;
}

/* Case-sensitive: does html[i..] start with lit? (entities) */
static int at_cs(const char *html, size_t i, size_t len, const char *lit) {
    size_t n = strlen(lit);
    return i + n <= len && strncmp(html + i, lit, n) == 0;
}

static int is_ws(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* ---- bounds-checked output with newline-run collapsing ------------------
 * Collapsing happens as text is written (not in a second pass), so the byte
 * offsets recorded for links stay correct. At most two '\n' in a row. */

typedef struct {
    char  *buf;
    size_t j, cap;
    int    nl;     /* length of the current run of '\n' */
} Out;

static void put(Out *o, unsigned char c) {
    if (c == '\n') {
        if (o->nl >= 2) return;
        o->nl++;
    } else {
        o->nl = 0;
    }
    if (o->j + 1 < o->cap) o->buf[o->j++] = (char)c;
}

static void puts_(Out *o, const char *s) { while (*s) put(o, (unsigned char)*s++); }

static int last_is_nl(const Out *o) { return o->j == 0 || o->buf[o->j - 1] == '\n'; }

/* UTF-8 encode a Unicode code point. */
static void put_utf8(Out *o, unsigned long cp) {
    if (cp < 0x80) {
        put(o, (unsigned char)cp);
    } else if (cp < 0x800) {
        put(o, (unsigned char)(0xC0 | (cp >> 6)));
        put(o, (unsigned char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        put(o, (unsigned char)(0xE0 | (cp >> 12)));
        put(o, (unsigned char)(0x80 | ((cp >> 6) & 0x3F)));
        put(o, (unsigned char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        put(o, (unsigned char)(0xF0 | (cp >> 18)));
        put(o, (unsigned char)(0x80 | ((cp >> 12) & 0x3F)));
        put(o, (unsigned char)(0x80 | ((cp >> 6) & 0x3F)));
        put(o, (unsigned char)(0x80 | (cp & 0x3F)));
    } else {
        put(o, '?');  /* out of Unicode range */
    }
}

/* ---- entities ----------------------------------------------------------- */

static const struct { const char *name; const char *text; } NAMED[] = {
    { "&nbsp;", " " },   { "&lt;", "<" },     { "&gt;", ">" },
    { "&amp;", "&" },    { "&quot;", "\"" },  { "&#39;", "'" },
    { "&apos;", "'" },   { "&mdash;", "--" }, { "&ndash;", "-" },
    { "&hellip;", "..." }, { "&copy;", "(c)" }, { "&reg;", "(R)" },
    { "&trade;", "(tm)" },
    { "&lsquo;", "\xe2\x80\x98" }, { "&rsquo;", "\xe2\x80\x99" },
    { "&ldquo;", "\xe2\x80\x9c" }, { "&rdquo;", "\xe2\x80\x9d" },
    { "&bull;", "\xe2\x80\xa2" },  { "&middot;", "\xc2\xb7" },
    { "&laquo;", "\xc2\xab" },      { "&raquo;", "\xc2\xbb" },
    { "&larr;", "\xe2\x86\x90" },  { "&rarr;", "\xe2\x86\x92" },
    { "&times;", "\xc3\x97" },      { "&deg;", "\xc2\xb0" },
    { "&euro;", "\xe2\x82\xac" },  { "&pound;", "\xc2\xa3" },
    { "&shy;", "" },                  { "&zwj;", "" }, { "&zwnj;", "" },
    { NULL, NULL }
};

/* html[i] is '&'. Decode one entity into o. Returns the index of the last
 * input byte consumed (i itself if this was a bare '&'). */
static size_t decode_entity(const char *html, size_t i, size_t len, Out *o) {
    int k;
    for (k = 0; NAMED[k].name; k++) {
        if (at_cs(html, i, len, NAMED[k].name)) {
            puts_(o, NAMED[k].text);
            return i + strlen(NAMED[k].name) - 1;
        }
    }
    if (i + 1 < len && html[i + 1] == '#') {
        /* Numeric entity &#NNN; (decimal) or &#xHH; (hex). */
        size_t lim = (len - i < 12) ? len - i : 12, s;
        const char *semi = NULL;
        for (s = 2; s < lim; s++) if (html[i + s] == ';') { semi = html + i + s; break; }
        if (semi) {
            char num[12];
            unsigned long cp;
            size_t n = (size_t)(semi - (html + i + 2));
            memcpy(num, html + i + 2, n);
            num[n] = '\0';
            if (num[0] == 'x' || num[0] == 'X') cp = strtoul(num + 1, NULL, 16);
            else cp = strtoul(num, NULL, 10);
            if (cp > 0) put_utf8(o, cp);
            return (size_t)(semi - html);
        }
    }
    put(o, '&');
    return i;
}

/* Decode the few entities that appear inside attribute values (above all
 * &amp; in query strings: href="?a=1&amp;b=2" means ?a=1&b=2). In place. */
static void decode_attr(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (*r == '&') {
            if (strncmp(r, "&amp;", 5) == 0)  { *w++ = '&';  r += 5; continue; }
            if (strncmp(r, "&#38;", 5) == 0)  { *w++ = '&';  r += 5; continue; }
            if (strncmp(r, "&quot;", 6) == 0) { *w++ = '"';  r += 6; continue; }
            if (strncmp(r, "&#39;", 5) == 0)  { *w++ = '\''; r += 5; continue; }
            if (strncmp(r, "&lt;", 4) == 0)   { *w++ = '<';  r += 4; continue; }
            if (strncmp(r, "&gt;", 4) == 0)   { *w++ = '>';  r += 4; continue; }
        }
        *w++ = *r++;
    }
    *w = '\0';
}

/* ---- tags and attributes ------------------------------------------------ */

/* Index of the '>' that ends the tag starting at html[i] (== '<'), honouring
 * quoted attribute values. If a quote is never closed, falls back to the
 * first '>' after i. Returns len if there is no '>' at all. */
static size_t tag_end(const char *html, size_t i, size_t len) {
    size_t k;
    char q = 0, prev = 0;
    for (k = i + 1; k < len; k++) {
        char c = html[k];
        if (q) {
            if (c == q) q = 0;
        } else if ((c == '"' || c == '\'') && prev == '=') {
            q = c;
        } else if (c == '>') {
            return k;
        }
        if (!is_ws(c)) prev = c;
    }
    if (q) {
        const char *g = memchr(html + i, '>', len - i);
        if (g) return (size_t)(g - html);
    }
    return len;
}

/* Find attribute `name` in the attribute text [p, end). If present, set
 * [*vs_out, *ve_out) to its raw value (empty for a bare boolean attribute)
 * and return 1. */
static int find_attr(const char *p, const char *end, const char *name,
                     const char **vs_out, const char **ve_out) {
    size_t want = strlen(name);
    while (p < end) {
        const char *ns, *vs, *ve;
        size_t nl;
        while (p < end && (is_ws(*p) || *p == '/')) p++;
        if (p >= end) break;
        ns = p;
        while (p < end && !is_ws(*p) && *p != '=' && *p != '/') p++;
        nl = (size_t)(p - ns);
        while (p < end && is_ws(*p)) p++;
        vs = ve = p;
        if (p < end && *p == '=') {
            p++;
            while (p < end && is_ws(*p)) p++;
            if (p < end && (*p == '"' || *p == '\'')) {
                char q = *p++;
                vs = p;
                while (p < end && *p != q) p++;
                ve = p;
                if (p < end) p++;
            } else {
                vs = p;
                while (p < end && !is_ws(*p)) p++;
                ve = p;
            }
        }
        if (nl == want && strncasecmp(ns, name, want) == 0) {
            *vs_out = vs;
            *ve_out = ve;
            return 1;
        }
    }
    return 0;
}

/* Look up attribute `name` in the attribute text [p, end). If present, copy
 * its value (entity-decoded, trimmed; "" for a bare boolean attribute) into
 * val and return 1. */
static int get_attr(const char *p, const char *end, const char *name,
                    char *val, size_t valsz) {
    const char *vs, *ve;
    size_t n;
    if (!find_attr(p, end, name, &vs, &ve)) return 0;
    if (valsz == 0) return 1;
    n = (size_t)(ve - vs);
    if (n >= valsz) n = valsz - 1;
    memcpy(val, vs, n);
    val[n] = '\0';
    decode_attr(val);
    {   /* trim */
        char *s = val, *e;
        while (is_ws(*s)) s++;
        if (s != val) memmove(val, s, strlen(s) + 1);
        e = val + strlen(val);
        while (e > val && is_ws(e[-1])) *--e = '\0';
    }
    return 1;
}

/* Attribute value of any length, entity-decoded but not trimmed (form
 * values are sent as written), malloc'd. *out = NULL if absent. Returns -1
 * on allocation failure, else 0. */
static int attr_dup(const char *p, const char *end, const char *name, char **out) {
    const char *vs, *ve;
    *out = NULL;
    if (!find_attr(p, end, name, &vs, &ve)) return 0;
    *out = (char *)malloc((size_t)(ve - vs) + 1);
    if (!*out) return -1;
    memcpy(*out, vs, (size_t)(ve - vs));
    (*out)[ve - vs] = '\0';
    decode_attr(*out);
    return 0;
}

static int in_list(const char *name, const char *const *list) {
    for (; *list; list++) if (strcmp(name, *list) == 0) return 1;
    return 0;
}

/* Void elements never have content or a closing tag. */
static const char *const VOID_EL[] = {
    "area", "base", "br", "col", "embed", "hr", "img", "input", "keygen",
    "link", "meta", "param", "source", "track", "wbr", NULL };
/* Raw-text elements: their content is not markup and is never shown. */
static const char *const RAW_EL[] = {
    "script", "style", "title", "textarea", "xmp", "noembed", "iframe", NULL };
/* Elements whose whole subtree produces no text (no JS, no plug-ins, no
 * form controls here). <noscript> is deliberately NOT here: with no
 * JavaScript, its content is exactly what the page wants us to show. */
static const char *const SKIP_EL[] = {
    "head", "svg", "math", "select", "button", "video", "audio", "canvas",
    "object", "dialog", "template", "datalist", "map", NULL };
/* Also skipped in reader mode. */
static const char *const READER_SKIP_EL[] = {
    "nav", "aside", "footer", "menu", NULL };
static const char *const BLOCK_EL[] = {
    "address", "article", "aside", "blockquote", "center", "dd", "details",
    "dialog", "div", "dl", "dt", "fieldset", "figcaption", "figure",
    "footer", "form", "h1", "h2", "h3", "h4", "h5", "h6", "header", "hgroup",
    "hr", "li", "main", "nav", "ol", "p", "pre", "section", "summary",
    "table", "tbody", "thead", "tfoot", "tr", "ul", "caption", "legend",
    "body", "html", "noscript", "menu", NULL };
/* Blocks that also get a blank line around them. */
static const char *const PARA_EL[] = {
    "p", "h1", "h2", "h3", "h4", "h5", "h6", "blockquote", "pre", "table",
    "figure", "hr", "dl", NULL };

/* ---- the renderer ------------------------------------------------------- */

typedef struct {
    PfLink *v;
    size_t  n, cap;
    int     failed;
} Links;

typedef struct {
    PfSpan *v;
    size_t  n, cap;
    int     failed;
} Spans;

static void links_add(Links *L, size_t start, size_t end, const char *href) {
    char *h;
    if (L->failed) return;
    if (L->n == L->cap) {
        size_t nc = L->cap ? L->cap * 2 : 16;
        PfLink *nv = (PfLink *)realloc(L->v, nc * sizeof(PfLink));
        if (!nv) { L->failed = 1; return; }
        L->v = nv;
        L->cap = nc;
    }
    h = (char *)malloc(strlen(href) + 1);
    if (!h) { L->failed = 1; return; }
    strcpy(h, href);
    L->v[L->n].start = start;
    L->v[L->n].end = end;
    L->v[L->n].href = h;
    L->n++;
}

static void spans_add(Spans *S, size_t start, size_t end, unsigned style) {
    if (S->failed) return;
    if (S->n == S->cap) {
        size_t nc = S->cap ? S->cap * 2 : 32;
        PfSpan *nv = (PfSpan *)realloc(S->v, nc * sizeof(PfSpan));
        if (!nv) { S->failed = 1; return; }
        S->v = nv;
        S->cap = nc;
    }
    S->v[S->n].start = start;
    S->v[S->n].end = end;
    S->v[S->n].style = style;
    S->n++;
}

typedef struct {
    PfForm *v;
    size_t  n, cap;
    int     failed;
} Forms;

static char *dupstr(const char *s) {
    char *d = (char *)malloc(strlen(s) + 1);
    if (d) strcpy(d, s);
    return d;
}

size_t pf_urlencode(const char *in, char *out, size_t outsz) {
    static const char HEX[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '*' || c == '-' || c == '.' || c == '_' || c == ' ') {
            if (o + 1 >= outsz) goto full;
            out[o++] = c == ' ' ? '+' : (char)c;
        } else {
            if (o + 3 >= outsz) goto full;
            out[o++] = '%';
            out[o++] = HEX[c >> 4];
            out[o++] = HEX[c & 15];
        }
    }
    if (outsz) out[o] = '\0';
    return o;
full:
    if (outsz) out[0] = '\0';
    return (size_t)-1;
}

/* Append "name=value" (encoded) to *dst, '&'-separated. */
static void form_add_pair(char **dst, const char *name, const char *value) {
    size_t nl = strlen(name) * 3 + 1, vl = strlen(value) * 3 + 1;
    size_t old = *dst ? strlen(*dst) : 0;
    char *n = (char *)malloc(nl), *v = (char *)malloc(vl), *d;
    if (!n || !v) { free(n); free(v); return; }
    pf_urlencode(name, n, nl);
    pf_urlencode(value, v, vl);
    d = (char *)realloc(*dst, old + strlen(n) + strlen(v) + 3);
    if (d) {
        sprintf(d + old, "%s%s=%s", old ? "&" : "", n, v);
        *dst = d;
    }
    free(n);
    free(v);
}

int pf_form_get_url(const char *action_abs, const char *encoded, char *out, size_t outsz) {
    size_t base = strcspn(action_abs, "?#");
    int n;
    if (outsz == 0) return -1;
    n = snprintf(out, outsz, "%.*s?%s", (int)base, action_abs, encoded);
    if (n < 0 || (size_t)n >= outsz) { out[0] = '\0'; return -1; }
    return 0;
}

int pf_form_url(const char *action_abs, const PfForm *f, const char *text,
                char *out, size_t outsz) {
    size_t tl = strlen(text) * 3 + 1, fl = strlen(f->field) * 3 + 1;
    char *te = (char *)malloc(tl), *fe = (char *)malloc(fl), *q = NULL;
    int rc = -1;
    if (te && fe) {
        pf_urlencode(text, te, tl);
        pf_urlencode(f->field, fe, fl);
        q = (char *)malloc(strlen(f->hidden) + strlen(fe) + strlen(te) + 3);
        if (q) {
            sprintf(q, "%s%s%s=%s", f->hidden, f->hidden[0] ? "&" : "", fe, te);
            rc = pf_form_get_url(action_abs, q, out, outsz);
        }
    }
    if (rc != 0 && outsz) out[0] = '\0';
    free(te);
    free(fe);
    free(q);
    return rc;
}

/* Append s URL-encoded at out[*o]; crlf: line breaks (\n, \r, \r\n) become
 * CRLF, as a textarea's are sent. Returns -1 if it does not fit. */
static int enc_put(char *out, size_t outsz, size_t *o, const char *s, int crlf) {
    static const char HEX[] = "0123456789ABCDEF";
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (crlf && (c == '\r' || c == '\n')) {
            if (*o + 6 >= outsz) return -1;
            memcpy(out + *o, "%0D%0A", 6);
            *o += 6;
            if (c == '\r' && s[1] == '\n') s++;
        } else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                   c == '*' || c == '-' || c == '.' || c == '_' || c == ' ') {
            if (*o + 1 >= outsz) return -1;
            out[(*o)++] = c == ' ' ? '+' : (char)c;
        } else {
            if (*o + 3 >= outsz) return -1;
            out[(*o)++] = '%';
            out[(*o)++] = HEX[c >> 4];
            out[(*o)++] = HEX[c & 15];
        }
    }
    return 0;
}

/* Append [&]name[suffix]=value. */
static int enc_pair(char *out, size_t outsz, size_t *o, const char *name,
                    const char *suffix, const char *value, int crlf) {
    if (*o > 0) {
        if (*o + 1 >= outsz) return -1;
        out[(*o)++] = '&';
    }
    if (enc_put(out, outsz, o, name, 0) || enc_put(out, outsz, o, suffix, 0)) return -1;
    if (*o + 1 >= outsz) return -1;
    out[(*o)++] = '=';
    return enc_put(out, outsz, o, value, crlf);
}

int pf_form_encode(const PfForm *f, const char *const *values, const int *checked,
                   int submit_index, char *out, size_t outsz) {
    size_t k, o = 0;
    if (outsz == 0) return -1;
    out[0] = '\0';
    for (k = 0; k < f->nfields; k++) {
        const PfField *fl = &f->fields[k];
        const char *v = fl->value;
        int st = checked ? checked[k] : fl->checked, r = 0;
        if (!fl->name[0]) continue;
        switch (fl->type) {
        case PF_FIELD_CHECKBOX:
        case PF_FIELD_RADIO:
            if (st) r = enc_pair(out, outsz, &o, fl->name, "", v, 0);
            break;
        case PF_FIELD_SELECT:
            if (st >= 0 && (size_t)st < fl->noptions)
                r = enc_pair(out, outsz, &o, fl->name, "", fl->option_values[st], 0);
            break;
        case PF_FIELD_SUBMIT:
            if ((long)k != (long)submit_index) break;
            if (fl->image)
                r = enc_pair(out, outsz, &o, fl->name, ".x", "0", 0) ||
                    enc_pair(out, outsz, &o, fl->name, ".y", "0", 0) ? -1 : 0;
            else
                r = enc_pair(out, outsz, &o, fl->name, "", v, 0);
            break;
        case PF_FIELD_HIDDEN:
            r = enc_pair(out, outsz, &o, fl->name, "", v, 0);
            break;
        default:     /* text-like and textarea */
            if (values && values[k]) v = values[k];
            r = enc_pair(out, outsz, &o, fl->name, "", v, fl->type == PF_FIELD_TEXTAREA);
            break;
        }
        if (r) { out[0] = '\0'; return -1; }
    }
    out[o] = '\0';
    return 0;
}

static void form_free(PfForm *f) {
    size_t k, m;
    free(f->action);
    free(f->field);
    free(f->hidden);
    free(f->title);
    for (k = 0; k < f->nfields; k++) {
        PfField *fl = &f->fields[k];
        free(fl->name);
        free(fl->value);
        free(fl->label);
        for (m = 0; m < fl->noptions; m++) {
            free(fl->options[m]);
            free(fl->option_values[m]);
        }
        free(fl->options);
        free(fl->option_values);
    }
    free(f->fields);
}

#define NOSTART ((size_t)-1)
#define MAX_DEPTH 512

/* Element flags */
#define E_SKIP 1u    /* subtree produces no text */
#define E_READ 2u    /* reader-mode root (main/article) */
#define E_PRE  4u    /* whitespace preserved */
#define E_LINK 8u    /* <a href> */
#define E_LIST 16u   /* ul/ol/menu */
#define E_OL   32u

typedef struct {
    char     name[16];
    unsigned f;
    unsigned style;     /* PF_* style this element applies, 0 if none */
    size_t   start;     /* where its styled/linked text starts, NOSTART until text */
    char    *href;      /* E_LINK only (malloc'd) */
    char    *label;     /* E_LINK: aria-label/title, else first img alt (malloc'd) */
    int      had_img;   /* E_LINK: contained an <img> */
    char    *img;       /* E_LINK: PF_HREF_IMAGE + its first image's URL (malloc'd) */
    int      counter;   /* E_OL: last item number */
} Elem;

typedef struct {
    Out      o;
    Links   *links;     /* NULL: plain mode, URLs shown inline */
    Spans   *spans;     /* NULL in plain mode */
    int      reader;    /* reader mode in effect */
    Elem     st[MAX_DEPTH];
    int      depth;
    int      skip, read, pre, lists;   /* counts of open elements with E_* */
    int      unstarted;                /* open styled/link elements awaiting text */
    int      link_open;                /* an <a href> is on the stack */
    int      pending_space, cell_gap, cells;
    int      cells_open;               /* open td/th elements */
    size_t   cell_start;               /* output offset where the current cell began */
    Forms   *forms;                    /* NULL in plain mode */
    int      cur_form;                 /* index of the open form, -1 none */
    size_t   form_end;                 /* where it ends in the source */
    int      form_shown;               /* its control has been placed */
    const char *html;                  /* the source, for looking ahead past </a> */
    size_t   html_len;
    size_t   after;                    /* just past the </a> being closed; 0 = unknown */
} R;

static int visible(const R *r) {
    return r->skip == 0 && (!r->reader || r->read > 0);
}

/* About to write visible text: emit any pending collapsed whitespace, and
 * mark where open styled elements and links start. */
static void before_text(R *r) {
    if (r->o.j > 0 && !last_is_nl(&r->o)) {
        if (r->cell_gap) puts_(&r->o, "   ");
        else if (r->pending_space && r->o.buf[r->o.j - 1] != ' ') put(&r->o, ' ');
    }
    r->pending_space = r->cell_gap = 0;
    if (r->unstarted) {
        int d;
        for (d = 0; d < r->depth; d++) {
            Elem *e = &r->st[d];
            if ((e->style || (e->f & E_LINK)) && e->start == NOSTART) e->start = r->o.j;
        }
        r->unstarted = 0;
    }
}

static void text_byte(R *r, unsigned char c) {
    if (!visible(r)) return;
    if (!r->pre && is_ws((char)c)) { r->pending_space = 1; return; }
    before_text(r);
    put(&r->o, c);
}

static void text_str(R *r, const char *s) { while (*s) text_byte(r, (unsigned char)*s++); }

/* A line break (para: blank line) at a block boundary. */
static void block(R *r, int para) {
    if (!visible(r)) return;
    /* A block at the very start of a table cell (e.g. HN's <center>) does
     * not break the row; the cell gap still separates it. */
    if (r->cells_open > 0 && r->o.j == r->cell_start) return;
    r->pending_space = r->cell_gap = 0;
    if (r->o.j == 0) return;
    if (!last_is_nl(&r->o)) put(&r->o, '\n');
    if (para) put(&r->o, '\n');   /* put() caps a run at two */
}

/* End of an element's text: the output offset, minus trailing line breaks
 * that its own block children wrote (a span should not cover them). */
static size_t text_end(const R *r, size_t start) {
    size_t end = r->o.j;
    while (end > start && r->o.buf[end - 1] == '\n') end--;
    return end;
}

static int image_url(const char *a, const char *ae, char *url, size_t urlsz);

/* Is the next thing in the source (past r->after) an <a> with this href,
 * with no text in between? */
static int next_link_is(const R *r, const char *href) {
    size_t i = r->after, stop;
    if (i == 0 || !r->html) return 0;
    stop = (r->html_len - i > 4096) ? i + 4096 : r->html_len;
    while (i < stop) {
        char c = r->html[i];
        if (is_ws(c)) { i++; continue; }
        if (c != '<') return 0;                    /* text (or an entity) */
        if (at(r->html, i, r->html_len, "<!--")) {
            while (i + 3 <= stop && !(r->html[i] == '-' && r->html[i + 1] == '-' &&
                                      r->html[i + 2] == '>')) i++;
            i += 3;
            continue;
        }
        if (i + 2 < r->html_len && (r->html[i + 1] == 'a' || r->html[i + 1] == 'A') &&
            (is_ws(r->html[i + 2]) || r->html[i + 2] == '>')) {
            size_t e = tag_end(r->html, i, r->html_len);
            char v[2048];
            const char *ae = r->html + (e < r->html_len ? e : r->html_len);
            return get_attr(r->html + i + 2, ae, "href", v, sizeof(v)) && !strcmp(v, href);
        }
        i = tag_end(r->html, i, r->html_len) + 1;  /* some other tag: look past it */
    }
    return 0;
}

/* An image-only link repeating the href of the link just before or just
 * after it (BBC: photo link beside the headline link) is not worth a line. */
static int duplicates_neighbour(const R *r, const char *href) {
    const Links *L = r->links;
    if (L->n > 0 && !strcmp(L->v[L->n - 1].href, href)) {
        size_t k;
        for (k = L->v[L->n - 1].end; k < r->o.j; k++)
            if (!is_ws(r->o.buf[k])) break;
        if (k >= r->o.j) return 1;
    }
    return next_link_is(r, href);
}

/* MediaWiki file pages: the link wraps a decoration or a picture we cannot
 * offer, and the page it leads to is of no use here. */
static int is_file_page(const char *href) {
    return strstr(href, "/wiki/File:") || strstr(href, "/wiki/Image:");
}

/* Alt text that says nothing ("icon", "image"...) is as good as none. */
static int alt_generic(const char *alt) {
    static const char *const G[] = { "icon", "image", "logo", "photo", "picture",
                                     "img", "spacer", NULL };
    size_t i;
    for (i = 0; G[i]; i++) if (strcasecmp(alt, G[i]) == 0) return 1;
    return 0;
}

static void elem_close(R *r, Elem *e) {
    if (e->f & E_LINK) {
        if (visible(r)) {
            if (r->links) {
                /* No visible text: name it by aria-label/title/img alt; an
                 * image link with none of those is "[link]"; a text-less,
                 * image-less link is a CSS icon and is left out. */
                if (e->start == NOSTART) {
                    if (e->label && e->label[0]) {
                        /* a photo link beside its headline link says it twice */
                        if (!(e->had_img && duplicates_neighbour(r, e->href)))
                            text_str(r, e->label);
                    } else if (e->img) {
                        /* An unnamed picture that links to its own page
                         * (Wikipedia's File: pages, galleries): offering
                         * the picture is more use than "[link]". */
                        free(e->href);
                        e->href = e->img;
                        e->img = NULL;
                        text_str(r, "[image]");
                    } else if (e->had_img) {
                        if (!is_file_page(e->href) && !duplicates_neighbour(r, e->href))
                            text_str(r, "[link]");
                    }
                }
                if (e->start != NOSTART && text_end(r, e->start) > e->start)
                    links_add(r->links, e->start, text_end(r, e->start), e->href);
            } else if (e->href) {
                put(&r->o, ' '); put(&r->o, '<'); puts_(&r->o, e->href); put(&r->o, '>');
            }
        }
        r->link_open = 0;
    }
    if (e->style && r->spans && e->start != NOSTART && text_end(r, e->start) > e->start)
        spans_add(r->spans, e->start, text_end(r, e->start), e->style);
    free(e->href);
    free(e->label);
    free(e->img);
    e->href = e->label = e->img = NULL;
}

/* Pop the stack down to (and including) index d. */
static void pop_to(R *r, int d) {
    while (r->depth > d) {
        Elem *e = &r->st[r->depth - 1];
        int para;
        elem_close(r, e);     /* while still on the stack: "[link]" must start it */
        r->depth--;
        if (e->f & E_SKIP) r->skip--;
        if (e->f & E_READ) r->read--;
        if (e->f & E_PRE)  r->pre--;
        if (e->f & E_LIST) r->lists--;
        if (!strcmp(e->name, "td") || !strcmp(e->name, "th")) r->cells_open--;
        para = in_list(e->name, PARA_EL) ||
               ((e->f & E_LIST) && r->lists == 0);
        if (in_list(e->name, BLOCK_EL)) block(r, para);
    }
}

static int find_open(const R *r, const char *name) {
    int d;
    for (d = r->depth - 1; d >= 0; d--) if (strcmp(r->st[d].name, name) == 0) return d;
    return -1;
}

/* Hidden by attribute: hidden, aria-hidden="true", inline display:none /
 * visibility:hidden, or a common "visually hidden" class. */
static int attr_hidden(const char *a, const char *ae) {
    char v[256];
    if (get_attr(a, ae, "hidden", NULL, 0)) return 1;
    if (get_attr(a, ae, "aria-hidden", v, sizeof(v)) && strcasecmp(v, "true") == 0) return 1;
    if (get_attr(a, ae, "style", v, sizeof(v))) {
        char *w = v, *s;
        for (s = v; *s; s++) if (!is_ws(*s)) *w++ = (char)((*s >= 'A' && *s <= 'Z') ? *s + 32 : *s);
        *w = '\0';
        if (strstr(v, "display:none") || strstr(v, "visibility:hidden")) return 1;
    }
    if (get_attr(a, ae, "class", v, sizeof(v))) {
        static const char *const HID[] = { "hidden", "sr-only", "visually-hidden",
                                           "visuallyhidden", "screen-reader-text", NULL };
        char *tok = v;
        while (*tok) {
            char *e = tok;
            char save;
            while (*e && !is_ws(*e)) e++;
            save = *e; *e = '\0';
            if (in_list(tok, HID)) return 1;
            /* Closed-until-clicked menus and overlays: without CSS and JS
             * they would show as walls of links (Wikipedia's language list,
             * cookie banners), and MediaWiki's "[edit]" section links. Matched
             * as substrings of a class name. */
            if (strstr(tok, "dropdown") || strstr(tok, "cookie") ||
                strstr(tok, "consent") || strstr(tok, "modal") ||
                strstr(tok, "popover") ||
                strstr(tok, "editsection")) return 1;   /* MediaWiki "[edit]" */
            *e = save;
            tok = e;
            while (is_ws(*tok)) tok++;
        }
    }
    return 0;
}

/* Shorten s to at most max bytes plus "...", never splitting a UTF-8
 * character (a split one would make the whole page invalid UTF-8). */
static void utf8_shorten(char *s, size_t max) {
    size_t n = strlen(s);
    if (n <= max) return;
    n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    strcpy(s + n, "...");
}

/* ---- forms: collecting fields ------------------------------------------ */

/* Lower-cased tag name of the tag at html[i] (== '<') into name. Returns
 * the index just past the name, where the attributes start. */
static size_t read_tag_name(const char *html, size_t i, size_t len, char *name,
                            size_t namesz, int *closing) {
    size_t ns, k, nl = 0;
    *closing = (i + 1 < len && html[i + 1] == '/');
    ns = i + 1 + (size_t)*closing;
    for (k = ns; k < len; k++) {
        char ch = html[k];
        int ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                 (k > ns && ((ch >= '0' && ch <= '9') || ch == '-' || ch == ':'));
        if (!ok) break;
        if (nl < namesz - 1) name[nl++] = (char)((ch >= 'A' && ch <= 'Z') ? ch + 32 : ch);
    }
    name[nl] = '\0';
    return k;
}

/* Index of the '<' of the first </name> at or after from, else len. */
static size_t find_close(const char *html, size_t from, size_t len, const char *name) {
    size_t nl = strlen(name), m;
    for (m = from; m + 2 + nl <= len; m++) {
        if (html[m] == '<' && html[m + 1] == '/' &&
            strncasecmp(html + m + 2, name, nl) == 0 &&
            (m + 2 + nl == len || html[m + 2 + nl] == '>' || is_ws(html[m + 2 + nl])))
            return m;
    }
    return len;
}

typedef struct {
    size_t i;          /* the '<' */
    size_t k;          /* just past the name: the attributes start here */
    size_t te;         /* the '>' that ends it (len if none) */
    int    closing;
    char   name[16];
} Tag;

/* The next tag starting in [*pos, stop) (stop <= len), skipping comments
 * and <!...> / <?...>. Sets *pos just past it. Returns 0 if none. */
static int next_tag(const char *html, size_t len, size_t stop, size_t *pos, Tag *t) {
    size_t i = *pos;
    while (i < stop) {
        const char *lt = (const char *)memchr(html + i, '<', stop - i);
        if (!lt) break;
        i = (size_t)(lt - html);
        if (at(html, i, len, "<!--")) {
            size_t k;
            for (k = i + 4; k + 3 <= len; k++)
                if (html[k] == '-' && html[k + 1] == '-' && html[k + 2] == '>') break;
            i = (k + 3 <= len) ? k + 3 : len;
            continue;
        }
        if (i + 1 < len && (html[i + 1] == '!' || html[i + 1] == '?')) {
            i = tag_end(html, i, len) + 1;
            continue;
        }
        t->k = read_tag_name(html, i, len, t->name, sizeof(t->name), &t->closing);
        if (!t->name[0]) { i++; continue; }
        t->i = i;
        t->te = tag_end(html, i, len);
        *pos = t->te < len ? t->te + 1 : len;
        return 1;
    }
    *pos = stop;
    return 0;
}

/* After next_tag returned the open tag of a raw-text element: move *pos
 * past its close tag. Returns where its content ends. */
static size_t skip_raw(const char *html, size_t len, const Tag *t, size_t *pos) {
    size_t m = find_close(html, *pos, len, t->name);
    *pos = m < len ? tag_end(html, m, len) + 1 : len;
    if (*pos > len) *pos = len;
    return m;
}

#define TX_COLLAPSE 1u   /* collapse and trim whitespace */
#define TX_RAW      2u   /* markup is text (textarea); entities still decoded */

/* The text of html[s, e): tags dropped (with the content of script, style,
 * select, textarea...), entities decoded. Shortened to max bytes + "..." on
 * a character boundary if max > 0. malloc'd; NULL on allocation failure. */
static char *text_of(const char *html, size_t s, size_t e, unsigned mode, size_t max) {
    size_t i, n = 0;
    int sp = 0;
    char *d;
    if (e < s) e = s;
    d = (char *)malloc(e - s + 8);   /* decoding never makes text longer */
    if (!d) return NULL;
    for (i = s; i < e; i++) {
        char tmp[16];
        size_t tl = 1, q;
        tmp[0] = html[i];
        if (html[i] == '<' && !(mode & TX_RAW)) {
            if (at(html, i, e, "<!--")) {
                size_t k;
                for (k = i + 4; k + 3 <= e; k++)
                    if (html[k] == '-' && html[k + 1] == '-' && html[k + 2] == '>') break;
                i = (k + 3 <= e) ? k + 2 : e;
                continue;
            } else {
                char name[16];
                int cl;
                size_t te;
                read_tag_name(html, i, e, name, sizeof(name), &cl);
                if (name[0]) {
                    te = tag_end(html, i, e);
                    if (!cl && (in_list(name, RAW_EL) || !strcmp(name, "select"))) {
                        size_t m = find_close(html, te < e ? te + 1 : e, e, name);
                        te = m < e ? tag_end(html, m, e) : e;
                    }
                    if (!strcmp(name, "br")) sp = 1;
                    i = te;
                    continue;
                }
            }
        } else if (html[i] == '&') {
            Out t;
            t.buf = tmp; t.j = 0; t.cap = sizeof(tmp); t.nl = 0;
            i = decode_entity(html, i, e, &t);
            tl = t.j;
        }
        for (q = 0; q < tl; q++) {
            if ((mode & TX_COLLAPSE) && is_ws(tmp[q])) { sp = 1; continue; }
            if (sp && n > 0) d[n++] = ' ';
            sp = 0;
            d[n++] = tmp[q];
        }
    }
    d[n] = '\0';
    if (max) utf8_shorten(d, max);
    return d;
}

/* malloc'd copy of s shortened to max bytes (+ "..."). */
static char *dup_short(const char *s, size_t max) {
    char *d = (char *)malloc(strlen(s) + 4);
    if (d) { strcpy(d, s); utf8_shorten(d, max); }
    return d;
}

static int type_is(const char *type, const char *const *list) {
    for (; *list; list++) if (strcasecmp(type, *list) == 0) return 1;
    return 0;
}

/* The text field types a simple search form may have (the only form kind
 * PocketFox handled before full forms). */
static const char *const SEARCH_TYPES[] = { "text", "search", "url", "email", "tel", NULL };

/* Collecting one form's fields. */
typedef struct {
    PfForm *f;
    size_t  cap;                         /* allocated f->fields */
    int     failed;
    size_t  nlab;                        /* <label for=id> texts */
    char   *lab_id[PF_MAX_FIELDS];
    char   *lab_text[PF_MAX_FIELDS];
    unsigned char rank[PF_MAX_FIELDS];   /* source of each field's label: lower wins */
    int     search_idx;                  /* first field of a SEARCH_TYPES type, -1 */
    int     nsearch;                     /* how many */
    int     nother;                      /* other user-editable fields */
    char   *legend;
    char   *submit_title;
} Collect;

#define RANK_FIXED  0   /* SUBMIT text: never replaced */
#define RANK_FOR    1
#define RANK_WRAP   2
#define RANK_PLACE  3
#define RANK_ARIA   4
#define RANK_NAME   5

static void set_label(Collect *c, size_t idx, const char *text, int rank) {
    char *d = dupstr(text);
    if (!d) { c->failed = 1; return; }
    free(c->f->fields[idx].label);
    c->f->fields[idx].label = d;
    c->rank[idx] = (unsigned char)rank;
}

/* Add a field; value is taken over (may be NULL = ""). Returns its index,
 * or -1 if the form is full or allocation failed. */
static int add_field(Collect *c, int type, const char *nm, char *value,
                     const char *a, const char *ae) {
    PfForm *f = c->f;
    PfField *fl;
    size_t idx, k;
    char v[2048];
    if (c->failed || f->nfields >= PF_MAX_FIELDS) { free(value); return -1; }
    if (f->nfields == c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 8;
        PfField *nv = (PfField *)realloc(f->fields, nc * sizeof(PfField));
        if (!nv) { c->failed = 1; free(value); return -1; }
        f->fields = nv;
        c->cap = nc;
    }
    idx = f->nfields;
    fl = &f->fields[idx];
    memset(fl, 0, sizeof(*fl));
    fl->type = type;
    fl->name = dupstr(nm);
    fl->value = value ? value : dupstr("");
    if (!fl->name || !fl->value) {
        free(fl->name); free(fl->value);
        c->failed = 1;
        return -1;
    }
    f->nfields++;
    fl->required = get_attr(a, ae, "required", NULL, 0);
    c->rank[idx] = 255;
    if (type == PF_FIELD_SUBMIT) return (int)idx;   /* caller labels it */
    if (get_attr(a, ae, "id", v, sizeof(v)) && v[0])
        for (k = 0; k < c->nlab; k++)
            if (!strcmp(c->lab_id[k], v) && c->lab_text[k][0]) {
                set_label(c, idx, c->lab_text[k], RANK_FOR);
                break;
            }
    if (c->rank[idx] > RANK_PLACE && get_attr(a, ae, "placeholder", v, sizeof(v)) && v[0]) {
        utf8_shorten(v, 200);
        set_label(c, idx, v, RANK_PLACE);
    }
    if (c->rank[idx] > RANK_ARIA && get_attr(a, ae, "aria-label", v, sizeof(v)) && v[0]) {
        utf8_shorten(v, 200);
        set_label(c, idx, v, RANK_ARIA);
    }
    if (c->rank[idx] > RANK_NAME) set_label(c, idx, nm, RANK_NAME);
    return (int)idx;
}

static int add_option(Collect *c, PfField *fl, char *text, char *value) {
    char **no, **nv;
    if (fl->noptions >= PF_MAX_OPTIONS) { free(text); free(value); return 0; }
    no = (char **)realloc(fl->options, (fl->noptions + 1) * sizeof(char *));
    if (no) fl->options = no;
    nv = (char **)realloc(fl->option_values, (fl->noptions + 1) * sizeof(char *));
    if (nv) fl->option_values = nv;
    if (!no || !nv) { free(text); free(value); c->failed = 1; return -1; }
    fl->options[fl->noptions] = text;
    fl->option_values[fl->noptions] = value;
    fl->noptions++;
    return 0;
}

/* An <input> of the form. */
static void collect_input(Collect *c, const char *a, const char *ae, int *label_field) {
    char type[32], nm[256], v[2048];
    char *val;
    int idx, t;
    if (!get_attr(a, ae, "type", type, sizeof(type)) || !type[0]) strcpy(type, "text");
    if (!strcasecmp(type, "file")) { c->f->unsupported = 1; return; }
    if (!strcasecmp(type, "reset") || !strcasecmp(type, "button")) return;
    if (!get_attr(a, ae, "name", nm, sizeof(nm))) nm[0] = '\0';
    if (attr_dup(a, ae, "value", &val) < 0) { c->failed = 1; return; }
    if (!strcasecmp(type, "submit") || !strcasecmp(type, "image")) {
        int image = !strcasecmp(type, "image");
        const char *lab = "Submit";
        idx = add_field(c, PF_FIELD_SUBMIT, nm, val, a, ae);
        if (idx < 0) return;
        c->f->fields[idx].image = image;
        if (image) {
            if (get_attr(a, ae, "alt", v, sizeof(v)) && v[0]) lab = v;
        } else if (get_attr(a, ae, "value", v, sizeof(v)) && v[0]) {
            lab = v;
        }
        if (lab == v) utf8_shorten(v, 200);
        set_label(c, (size_t)idx, lab, RANK_FIXED);
        if (lab == v && !c->submit_title) {
            c->submit_title = dupstr(v);
            if (!c->submit_title) c->failed = 1;
        }
        return;
    }
    if (!nm[0]) { free(val); return; }
    if (!strcasecmp(type, "hidden")) t = PF_FIELD_HIDDEN;
    else if (!strcasecmp(type, "checkbox")) t = PF_FIELD_CHECKBOX;
    else if (!strcasecmp(type, "radio")) t = PF_FIELD_RADIO;
    else if (!strcasecmp(type, "password")) t = PF_FIELD_PASSWORD;
    else if (!strcasecmp(type, "email")) t = PF_FIELD_EMAIL;
    else if (!strcasecmp(type, "search")) t = PF_FIELD_SEARCH;
    else if (!strcasecmp(type, "number")) t = PF_FIELD_NUMBER;
    else if (!strcasecmp(type, "url")) t = PF_FIELD_URL;
    else if (!strcasecmp(type, "tel")) t = PF_FIELD_TEL;
    else t = PF_FIELD_TEXT;
    if ((t == PF_FIELD_CHECKBOX || t == PF_FIELD_RADIO) && !val) {
        val = dupstr("on");
        if (!val) { c->failed = 1; return; }
    }
    idx = add_field(c, t, nm, val, a, ae);
    if (idx < 0) return;
    if (t == PF_FIELD_HIDDEN) return;
    if (type_is(type, SEARCH_TYPES)) {
        if (c->search_idx < 0) c->search_idx = idx;
        c->nsearch++;
    } else {
        c->nother++;
    }
    if (*label_field == -1) *label_field = idx;
    if ((t == PF_FIELD_CHECKBOX || t == PF_FIELD_RADIO) && get_attr(a, ae, "checked", NULL, 0)) {
        c->f->fields[idx].checked = 1;
        if (t == PF_FIELD_RADIO) {   /* one checked radio per group: the last wins */
            int k;
            for (k = 0; k < idx; k++)
                if (c->f->fields[k].type == PF_FIELD_RADIO &&
                    !strcmp(c->f->fields[k].name, nm)) c->f->fields[k].checked = 0;
        }
    }
}

/* Collect the form whose start tag has attributes [fa, fae) and whose
 * content starts at s: its fields up to the first </form> (forms do not
 * nest; a nested <form> tag is ignored, as browsers do). *end_out = where
 * the form ends (the '<' of </form>, else len). f must be zeroed; on
 * failure it is left partly filled for form_free. Returns 0, or -1 on
 * allocation failure. */
static int form_collect(const char *html, size_t len, size_t s, const char *fa,
                        const char *fae, PfForm *f, size_t *end_out) {
    Collect *c;
    Tag t;
    size_t pos, end = len, k, label_s = 0;
    int label_field = -2;            /* -2: no wrapping label open, -1: open, no field yet */
    int in_select = -1;              /* field index of the open select; -2 skipped one */
    int fs_depth = 0, fs_disabled = 0;
    char v[2048];
    int rc;

    c = (Collect *)calloc(1, sizeof(Collect));
    if (!c) return -1;
    c->f = f;
    c->search_idx = -1;

    if (!get_attr(fa, fae, "action", v, sizeof(v))) v[0] = '\0';
    f->action = dupstr(v);
    f->method = PF_FORM_GET;
    if (get_attr(fa, fae, "method", v, sizeof(v))) {
        if (!strcasecmp(v, "post")) f->method = PF_FORM_POST;
        else if (!strcasecmp(v, "dialog")) f->unsupported = 1;
    }
    if (get_attr(fa, fae, "enctype", v, sizeof(v)) &&
        (!strncasecmp(v, "multipart/form-data", 19) || !strncasecmp(v, "text/plain", 10)))
        f->unsupported = 1;
    if (!f->action) c->failed = 1;

    /* pass 1: where the form ends, and the <label for=id> texts */
    pos = s;
    while (!c->failed && next_tag(html, len, len, &pos, &t)) {
        const char *a = html + t.k, *ae = html + (t.te < len ? t.te : len);
        if (t.closing) {
            if (!strcmp(t.name, "form")) { end = t.i; break; }
            continue;
        }
        if (in_list(t.name, RAW_EL)) { skip_raw(html, len, &t, &pos); continue; }
        if (!strcmp(t.name, "label") && c->nlab < PF_MAX_FIELDS &&
            get_attr(a, ae, "for", v, sizeof(v)) && v[0]) {
            size_t lim = len - pos > 4096 ? pos + 4096 : len;
            char *id = dupstr(v);
            char *tx = text_of(html, pos, find_close(html, pos, lim, "label"), TX_COLLAPSE, 200);
            if (!id || !tx) { free(id); free(tx); c->failed = 1; break; }
            c->lab_id[c->nlab] = id;
            c->lab_text[c->nlab++] = tx;
        }
    }

    /* pass 2: the fields */
    pos = s;
    while (!c->failed && next_tag(html, len, end, &pos, &t)) {
        const char *a = html + t.k, *ae = html + (t.te < len ? t.te : len);
        size_t lim = end - pos > 4096 ? pos + 4096 : end;
        int disabled;
        if (pos > end) lim = end;
        if (t.closing) {
            if (!strcmp(t.name, "label")) {
                if (label_field >= 0 && c->rank[label_field] > RANK_WRAP) {
                    char *tx = text_of(html, label_s, t.i, TX_COLLAPSE, 200);
                    if (!tx) c->failed = 1;
                    else if (tx[0]) set_label(c, (size_t)label_field, tx, RANK_WRAP);
                    free(tx);
                }
                label_field = -2;
            } else if (!strcmp(t.name, "select")) {
                in_select = -1;
            } else if (!strcmp(t.name, "fieldset") && fs_depth > 0) {
                if (fs_disabled == fs_depth) fs_disabled = 0;
                fs_depth--;
            }
            continue;
        }
        disabled = fs_disabled || get_attr(a, ae, "disabled", NULL, 0);
        if (!strcmp(t.name, "textarea")) {
            size_t cs = pos, m = skip_raw(html, len, &t, &pos);
            char nm[256];
            if (m > end) m = end;
            if (cs < m && html[cs] == '\r') cs++;     /* one leading line break is markup */
            if (cs < m && html[cs] == '\n') cs++;
            if (!disabled && get_attr(a, ae, "name", nm, sizeof(nm)) && nm[0]) {
                char *tx = text_of(html, cs, m, TX_RAW, 0);
                int idx;
                if (!tx) { c->failed = 1; break; }
                idx = add_field(c, PF_FIELD_TEXTAREA, nm, tx, a, ae);
                if (idx >= 0) {
                    c->nother++;
                    if (label_field == -1) label_field = idx;
                }
            }
            continue;
        }
        if (in_list(t.name, RAW_EL)) { skip_raw(html, len, &t, &pos); continue; }
        if (!strcmp(t.name, "fieldset")) {
            fs_depth++;
            if (!fs_disabled && get_attr(a, ae, "disabled", NULL, 0)) fs_disabled = fs_depth;
        } else if (!strcmp(t.name, "legend")) {
            if (!c->legend) {
                c->legend = text_of(html, pos, find_close(html, pos, lim, "legend"), TX_COLLAPSE, 60);
                if (!c->legend) c->failed = 1;
            }
        } else if (!strcmp(t.name, "label")) {
            label_s = pos;
            label_field = get_attr(a, ae, "for", v, sizeof(v)) && v[0] ? -2 : -1;
        } else if (!strcmp(t.name, "input")) {
            if (!disabled) collect_input(c, a, ae, &label_field);
        } else if (!strcmp(t.name, "select")) {
            char nm[256];
            in_select = -2;
            if (!disabled && get_attr(a, ae, "name", nm, sizeof(nm)) && nm[0]) {
                int idx = add_field(c, PF_FIELD_SELECT, nm, NULL, a, ae);
                if (idx >= 0) {
                    in_select = idx;
                    c->nother++;
                    if (label_field == -1) label_field = idx;
                }
            }
        } else if (!strcmp(t.name, "option") && in_select >= 0) {
            /* its text runs to the next option / optgroup / select tag */
            size_t p2 = pos, te = lim;
            Tag u;
            char *tx, *val;
            while (next_tag(html, len, lim, &p2, &u))
                if (!strcmp(u.name, "option") || !strcmp(u.name, "optgroup") ||
                    !strcmp(u.name, "select")) { te = u.i; break; }
            if (get_attr(a, ae, "disabled", NULL, 0)) continue;
            tx = text_of(html, pos, te, TX_COLLAPSE, 200);
            if (!tx) { c->failed = 1; break; }
            if (!tx[0] && get_attr(a, ae, "label", v, sizeof(v)) && v[0]) {
                free(tx);
                utf8_shorten(v, 200);
                tx = dupstr(v);
                if (!tx) { c->failed = 1; break; }
            }
            if (attr_dup(a, ae, "value", &val) < 0) { free(tx); c->failed = 1; break; }
            if (!val) {
                val = dupstr(tx);
                if (!val) { free(tx); c->failed = 1; break; }
            }
            {
                PfField *sel = &f->fields[in_select];
                size_t before = sel->noptions;
                if (add_option(c, sel, tx, val) < 0) break;
                if (sel->noptions > before && get_attr(a, ae, "selected", NULL, 0))
                    sel->checked = (int)before;     /* the last selected wins */
            }
        } else if (!strcmp(t.name, "button")) {
            char nm[256];
            char *val, *tx;
            int idx;
            if (get_attr(a, ae, "type", v, sizeof(v)) &&
                (!strcasecmp(v, "reset") || !strcasecmp(v, "button"))) continue;
            if (disabled) continue;
            if (!get_attr(a, ae, "name", nm, sizeof(nm))) nm[0] = '\0';
            if (attr_dup(a, ae, "value", &val) < 0) { c->failed = 1; break; }
            tx = text_of(html, pos, find_close(html, pos, lim, "button"), TX_COLLAPSE, 200);
            if (!tx) { free(val); c->failed = 1; break; }
            if (!tx[0] && val && val[0]) {
                free(tx);
                tx = dup_short(val, 200);
                if (!tx) { free(val); c->failed = 1; break; }
            }
            idx = add_field(c, PF_FIELD_SUBMIT, nm, val, a, ae);
            if (idx >= 0) set_label(c, (size_t)idx, tx[0] ? tx : "Submit", RANK_FIXED);
            if (tx[0] && !c->submit_title) {
                c->submit_title = tx;
                tx = NULL;
            }
            free(tx);
        }
    }
    *end_out = end;

    /* what the old one-text-field search form path needs */
    if (!c->failed) {
        f->field = dupstr(c->search_idx >= 0 ? f->fields[c->search_idx].name : "");
        f->hidden = dupstr("");
        if (!f->field || !f->hidden) c->failed = 1;
    }
    for (k = 0; !c->failed && k < f->nfields; k++) {
        PfField *fl = &f->fields[k];
        if (fl->type == PF_FIELD_HIDDEN ||
            ((fl->type == PF_FIELD_CHECKBOX || fl->type == PF_FIELD_RADIO) && fl->checked))
            form_add_pair(&f->hidden, fl->name, fl->value);
        if (fl->type == PF_FIELD_SELECT && fl->noptions > 0) {
            char *d = dupstr(fl->option_values[fl->checked]);
            if (!d) { c->failed = 1; break; }
            free(fl->value);
            fl->value = d;
        }
    }
    f->simple = !f->unsupported && f->method == PF_FORM_GET &&
                c->nsearch == 1 && c->nother == 0;
    if (!c->failed) {
        char *ti;
        if (c->legend && c->legend[0]) ti = c->legend;
        else if (get_attr(fa, fae, "aria-label", v, sizeof(v)) && v[0]) ti = v;
        else if (c->submit_title) ti = c->submit_title;
        else ti = "Form";
        f->title = dup_short(ti, 60);
        if (!f->title) c->failed = 1;
    }

    rc = c->failed ? -1 : 0;
    for (k = 0; k < c->nlab; k++) { free(c->lab_id[k]); free(c->lab_text[k]); }
    free(c->legend);
    free(c->submit_title);
    free(c);
    return rc;
}

/* A clickable control (form or image) at the current position. */
static void emit_control(R *r, const char *label, const char *href) {
    size_t st;
    if (!visible(r) || !r->links || r->link_open) return;
    before_text(r);
    st = r->o.j;
    text_str(r, label);
    if (r->o.j > st) links_add(r->links, st, r->o.j, href);
}

/* A form control tag (input, textarea, select, button) in the main pass:
 * place the open form's control at the first one that is shown. */
static void form_control(R *r, const char *name, const char *a, const char *ae) {
    PfForm *f;
    char type[32], v[2048], label[300], href[48];
    size_t k;
    int any = 0;
    if (!r->forms || r->cur_form < 0 || r->form_shown) return;
    f = &r->forms->v[r->cur_form];
    type[0] = '\0';
    if (!strcmp(name, "input") && (!get_attr(a, ae, "type", type, sizeof(type)) || !type[0]))
        strcpy(type, "text");
    snprintf(href, sizeof(href), "%s%d", PF_HREF_FORM, r->cur_form);
    if (f->simple) {
        /* as before full forms: "[placeholder ...]" at its one text field */
        if (strcmp(name, "input") || !type_is(type, SEARCH_TYPES) ||
            !get_attr(a, ae, "name", v, sizeof(v)) || !v[0] ||
            get_attr(a, ae, "disabled", NULL, 0)) return;
        r->form_shown = 1;
        if (!((get_attr(a, ae, "placeholder", v, sizeof(v)) && v[0]) ||
              (get_attr(a, ae, "aria-label", v, sizeof(v)) && v[0]) ||
              (get_attr(a, ae, "title", v, sizeof(v)) && v[0])))
            strcpy(v, "Search");
        utf8_shorten(v, 57);
        snprintf(label, sizeof(label), "[%.70s ...]", v);
        emit_control(r, label, href);
        return;
    }
    for (k = 0; k < f->nfields && !any; k++) if (f->fields[k].type != PF_FIELD_HIDDEN) any = 1;
    if (!any && !f->unsupported) return;                 /* hidden fields only */
    if (!strcasecmp(type, "hidden")) return;
    if (!visible(r) || r->link_open || attr_hidden(a, ae)) return;
    r->form_shown = 1;
    if (f->unsupported) {
        snprintf(label, sizeof(label), "[Form: %s (can't be sent)]", f->title);
        text_str(r, label);
    } else {
        snprintf(label, sizeof(label), "[Form: %s]", f->title);
        emit_control(r, label, href);
    }
}

/* Pick the image URL to offer: srcset's smallest candidate at least 400 px
 * wide (else its widest), then src, then common lazy-load attributes. */
static int image_url(const char *a, const char *ae, char *url, size_t urlsz) {
    char v[2048];
    url[0] = '\0';
    if (get_attr(a, ae, "srcset", v, sizeof(v)) && v[0]) {
        char *p = v, best[2048] = "", widest[2048] = "";
        long bestw = 0, widw = -1;
        while (*p) {
            char *u, *ue, *d;
            long w = 0;
            while (*p == ' ' || *p == ',') p++;
            if (!*p) break;
            u = p;
            while (*p && *p != ' ' && *p != ',') p++;
            ue = p;
            while (*p == ' ') p++;
            d = p;
            while (*p && *p != ',') p++;
            if (d < p && (p[-1] == 'w' || strchr(d, 'w'))) w = strtol(d, NULL, 10);
            else w = 1;    /* x descriptor or none */
            if (ue - u > 0 && (size_t)(ue - u) < sizeof(best)) {
                if (w >= 400 && (!bestw || w < bestw)) {
                    memcpy(best, u, (size_t)(ue - u)); best[ue - u] = '\0'; bestw = w;
                }
                if (w > widw) { memcpy(widest, u, (size_t)(ue - u)); widest[ue - u] = '\0'; widw = w; }
            }
        }
        snprintf(url, urlsz, "%s", best[0] ? best : widest);
    }
    if (!url[0] && get_attr(a, ae, "src", v, sizeof(v)) && v[0] && strncmp(v, "data:", 5) != 0)
        snprintf(url, urlsz, "%s", v);
    if (!url[0] && ((get_attr(a, ae, "data-src", v, sizeof(v)) && v[0]) ||
                    (get_attr(a, ae, "data-lazy-src", v, sizeof(v)) && v[0])))
        snprintf(url, urlsz, "%s", v);
    if (!url[0]) return 0;
    {   /* SVG: Mac OS X 10.4/10.5 cannot draw it */
        size_t n = strcspn(url, "?#");
        if (n >= 4 && strncasecmp(url + n - 4, ".svg", 4) == 0) return 0;
    }
    return 1;
}

static void open_tag(R *r, const char *name, const char *a, const char *ae, int selfclose) {
    Elem *e;
    unsigned f = 0, style = 0;
    char v[2048];

    if (strcmp(name, "br") == 0) {
        if (visible(r)) { r->pending_space = r->cell_gap = 0; put(&r->o, '\n'); }
        return;
    }
    if (strcmp(name, "img") == 0) {
        /* Images are not loaded. An image's alt text can name a link that
         * has no text of its own; that is decided when the link closes. */
        if (r->link_open) {
            int d = find_open(r, "a");
            if (d >= 0) {
                Elem *l = &r->st[d];
                char url[2048];
                long w = get_attr(a, ae, "width", v, sizeof(v)) ? strtol(v, NULL, 10) : 0;
                long h = get_attr(a, ae, "height", v, sizeof(v)) ? strtol(v, NULL, 10) : 0;
                l->had_img = 1;
                if (!l->img && r->links && !(w > 0 && w < 48) && !(h > 0 && h < 48) &&
                    image_url(a, ae, url, sizeof(url))) {
                    l->img = (char *)malloc(strlen(PF_HREF_IMAGE) + strlen(url) + 1);
                    if (l->img) sprintf(l->img, "%s%s", PF_HREF_IMAGE, url);
                }
                if (!l->label && get_attr(a, ae, "alt", v, sizeof(v)) && v[0] && !alt_generic(v)) {
                    l->label = (char *)malloc(strlen(v) + 1);
                    if (l->label) strcpy(l->label, v);
                }
            }
        } else if (r->links && visible(r) && !attr_hidden(a, ae)) {
            char url[2048], href[2100], label[96];
            long w = get_attr(a, ae, "width", v, sizeof(v)) ? strtol(v, NULL, 10) : 0;
            long h = get_attr(a, ae, "height", v, sizeof(v)) ? strtol(v, NULL, 10) : 0;
            if ((w > 0 && w < 48) || (h > 0 && h < 48)) return;   /* icons, pixels */
            if (!image_url(a, ae, url, sizeof(url))) return;
            snprintf(href, sizeof(href), "%s%s", PF_HREF_IMAGE, url);
            if (get_attr(a, ae, "alt", v, sizeof(v)) && v[0] && !alt_generic(v)) {
                utf8_shorten(v, 67);
                snprintf(label, sizeof(label), "[image: %.80s]", v);
            } else {
                snprintf(label, sizeof(label), "[image]");
            }
            emit_control(r, label, href);
        }
        return;
    }
    if (strcmp(name, "form") == 0 && r->forms && r->cur_form < 0 &&
        !r->forms->failed && r->forms->n < PF_MAX_FORMS) {
        /* a <form> inside an open form is ignored, as browsers do */
        Forms *F = r->forms;
        size_t start = (size_t)(ae - r->html) + (ae < r->html + r->html_len ? 1 : 0);
        if (F->n == F->cap) {
            size_t nc = F->cap ? F->cap * 2 : 4;
            PfForm *nv = (PfForm *)realloc(F->v, nc * sizeof(PfForm));
            if (!nv) { F->failed = 1; return; }
            F->v = nv;
            F->cap = nc;
        }
        memset(&F->v[F->n], 0, sizeof(PfForm));
        if (form_collect(r->html, r->html_len, start, a, ae, &F->v[F->n], &r->form_end) < 0)
            F->failed = 1;
        r->cur_form = (int)F->n++;      /* counted even if partial: freed with the page */
        r->form_shown = 0;
    }
    if (!strcmp(name, "input") || !strcmp(name, "select") || !strcmp(name, "button"))
        form_control(r, name, a, ae);
    if (strcmp(name, "body") == 0) {   /* body content ends an unclosed <head> */
        int d = find_open(r, "head");
        if (d >= 0) pop_to(r, d);
    }
    if (strcmp(name, "a") == 0 && r->link_open) {   /* <a> closes an open <a> */
        int d = find_open(r, "a");
        if (d >= 0) pop_to(r, d);
    }
    if (strcmp(name, "li") == 0 || strcmp(name, "dt") == 0 || strcmp(name, "dd") == 0) {
        /* an unclosed <li> ends at the next <li> of the same list */
        int d = find_open(r, name);
        int l = r->depth - 1;
        while (l >= 0 && !(r->st[l].f & E_LIST)) l--;
        if (d >= 0 && d > l) pop_to(r, d);
    }
    if (strcmp(name, "p") == 0) {
        int d = find_open(r, "p");
        if (d >= 0 && d == r->depth - 1) pop_to(r, d);
    }

    if (in_list(name, BLOCK_EL)) block(r, in_list(name, PARA_EL) ||
                                   ((!strcmp(name, "ul") || !strcmp(name, "ol")) && r->lists == 0));

    if (strcmp(name, "hr") == 0 || in_list(name, VOID_EL) || selfclose) return;

    if (in_list(name, SKIP_EL) || (r->reader && in_list(name, READER_SKIP_EL)) ||
        attr_hidden(a, ae))
        f |= E_SKIP;
    if (!strcmp(name, "main") || !strcmp(name, "article") ||
        (get_attr(a, ae, "role", v, sizeof(v)) && !strcasecmp(v, "main")))
        f |= E_READ;
    if (!strcmp(name, "pre")) { f |= E_PRE; style |= PF_MONO; }
    if (!strcmp(name, "ul") || !strcmp(name, "ol") || !strcmp(name, "menu")) f |= E_LIST;
    if (!strcmp(name, "ol")) f |= E_OL;
    if (!strcmp(name, "b") || !strcmp(name, "strong") || !strcmp(name, "th")) style |= PF_BOLD;
    if (!strcmp(name, "i") || !strcmp(name, "em") || !strcmp(name, "cite") ||
        !strcmp(name, "dfn") || !strcmp(name, "var")) style |= PF_ITALIC;
    if (!strcmp(name, "code") || !strcmp(name, "kbd") || !strcmp(name, "samp") ||
        !strcmp(name, "tt")) style |= PF_MONO;
    if (name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && name[2] == '\0')
        style |= PF_BOLD | PF_HEADING(name[1] - '0');

    /* list items, definition lists, table cells */
    if (!strcmp(name, "li") && visible(r)) {
        int l = r->depth - 1, k;
        while (l >= 0 && !(r->st[l].f & E_LIST)) l--;
        for (k = 1; k < r->lists; k++) puts_(&r->o, "  ");
        if (l >= 0 && (r->st[l].f & E_OL)) {
            char num[16];
            snprintf(num, sizeof(num), " %d. ", ++r->st[l].counter);
            puts_(&r->o, num);
        } else {
            puts_(&r->o, " - ");
        }
        r->pending_space = 0;
    }
    if (!strcmp(name, "dd") && visible(r)) { puts_(&r->o, "    "); r->pending_space = 0; }
    if (!strcmp(name, "tr")) { block(r, 0); r->cells = 0; }
    if ((!strcmp(name, "td") || !strcmp(name, "th")) && visible(r)) {
        if (r->cells++ > 0) r->cell_gap = 1;
    }
    if (!strcmp(name, "td") || !strcmp(name, "th")) {
        if (r->depth < MAX_DEPTH) r->cells_open++;
        r->cell_start = r->o.j;
    }

    if (r->depth >= MAX_DEPTH) return;    /* absurd nesting: stop tracking */
    e = &r->st[r->depth++];
    strncpy(e->name, name, sizeof(e->name) - 1);
    e->name[sizeof(e->name) - 1] = '\0';
    e->f = f;
    e->style = style;
    e->start = NOSTART;
    e->href = NULL;
    e->label = NULL;
    e->had_img = 0;
    e->img = NULL;
    e->counter = 0;
    if (!strcmp(name, "a") && get_attr(a, ae, "href", v, sizeof(v)) && v[0]) {
        e->href = (char *)malloc(strlen(v) + 1);
        if (e->href) { strcpy(e->href, v); e->f |= E_LINK; r->link_open = 1; }
        if (e->href && ((get_attr(a, ae, "aria-label", v, sizeof(v)) && v[0]) ||
                        (get_attr(a, ae, "title", v, sizeof(v)) && v[0]))) {
            e->label = (char *)malloc(strlen(v) + 1);
            if (e->label) strcpy(e->label, v);
        }
    }
    if (f & E_SKIP) r->skip++;
    if (f & E_READ) r->read++;
    if (f & E_PRE)  r->pre++;
    if (f & E_LIST) r->lists++;
    if (e->style || (e->f & E_LINK)) r->unstarted = 1;
}

/* Does the page have a reader-mode root (<main>, <article>, role="main")? */
static int has_reader_root(const char *html, size_t len) {
    size_t i;
    for (i = 0; i + 5 < len; i++) {
        if (html[i] != '<') continue;
        if ((at(html, i, len, "<main") && (is_ws(html[i + 5]) || html[i + 5] == '>')) ||
            (at(html, i, len, "<article") && i + 8 < len &&
             (is_ws(html[i + 8]) || html[i + 8] == '>')))
            return 1;
    }
    for (i = 0; i + 11 <= len; i++)
        if (at(html, i, len, "role=\"main\"") || at(html, i, len, "role='main'")) return 1;
    return 0;
}

/* links == NULL: plain-text mode, links shown inline as "text <URL>".
 * links != NULL: page mode, link spans recorded, no inline URLs. */
static char *render(const char *html, size_t html_len, Links *links, Spans *spans,
                    Forms *forms, unsigned opts, int *reader_used, size_t *out_len) {
    R *r;
    size_t i;
    char *text;

    r = (R *)calloc(1, sizeof(R));
    if (!r) return NULL;
    /* 2x + slack: bullets and numbering can make output longer than the
     * input; put() also refuses to write past cap. */
    r->o.cap = html_len * 2 + 64;
    r->o.buf = (char *)malloc(r->o.cap);
    if (!r->o.buf) { free(r); return NULL; }
    r->links = links;
    r->forms = forms;
    r->cur_form = -1;
    r->html = html;
    r->html_len = html_len;
    r->spans = spans;
    r->reader = (opts & PF_OPT_READER) && has_reader_root(html, html_len);
    if (reader_used) *reader_used = r->reader;

    for (i = 0; i < html_len; i++) {
        char c = html[i];
        if (c == '<') {
            size_t ns, k, e;
            int closing;
            char name[16];
            size_t nl;

            if (r->cur_form >= 0 && i >= r->form_end) r->cur_form = -1;  /* past </form> */
            if (at(html, i, html_len, "<!--")) {
                for (k = i + 4; k + 3 <= html_len; k++)
                    if (html[k] == '-' && html[k + 1] == '-' && html[k + 2] == '>') break;
                i = (k + 3 <= html_len) ? k + 2 : html_len;
                continue;
            }
            if (i + 1 < html_len && (html[i + 1] == '!' || html[i + 1] == '?')) {
                e = tag_end(html, i, html_len);
                i = e;
                continue;
            }
            k = read_tag_name(html, i, html_len, name, sizeof(name), &closing);
            ns = i + 1 + (size_t)closing;
            nl = strlen(name);
            if (nl == 0) {          /* not a tag: a literal '<' */
                text_byte(r, '<');
                continue;
            }
            e = tag_end(html, i, html_len);
            if (closing) {
                int d = find_open(r, name);
                if (d >= 0) { r->after = e + 1; pop_to(r, d); r->after = 0; }
                else if (!strcmp(name, "p") || !strcmp(name, "br")) block(r, 0);
            } else if (in_list(name, RAW_EL)) {
                /* skip to the matching close tag */
                size_t m;
                if (!strcmp(name, "textarea"))
                    form_control(r, name, html + k, html + (e < html_len ? e : html_len));
                m = find_close(html, e < html_len ? e + 1 : html_len, html_len, name);
                if (m >= html_len) { i = html_len; continue; }
                e = tag_end(html, m, html_len);
            } else {
                const char *ae = html + (e < html_len ? e : html_len);
                int selfclose = (e < html_len && e > ns && html[e - 1] == '/');
                open_tag(r, name, html + k, ae, selfclose);
            }
            i = e;    /* the loop's i++ moves past '>' */
            continue;
        }
        if (c == '&') {
            char tmp[16];
            Out t;
            size_t q;
            t.buf = tmp; t.j = 0; t.cap = sizeof(tmp); t.nl = 0;
            i = decode_entity(html, i, html_len, &t);
            for (q = 0; q < t.j; q++) text_byte(r, (unsigned char)tmp[q]);
            continue;
        }
        text_byte(r, (unsigned char)c);
    }
    pop_to(r, 0);

    /* no trailing blank lines */
    while (r->o.j > 0 && r->o.buf[r->o.j - 1] == '\n' && r->o.j > 1 &&
           r->o.buf[r->o.j - 2] == '\n')
        r->o.j--;
    r->o.buf[r->o.j] = '\0';
    if (out_len) *out_len = r->o.j;
    text = r->o.buf;
    free(r);
    return text;
}

PfPage *pf_render_page_opts(const char *html, size_t html_len, unsigned opts) {
    Links L;
    Spans S;
    Forms F;
    PfPage *page = (PfPage *)calloc(1, sizeof(PfPage));
    if (!page) return NULL;
    memset(&L, 0, sizeof(L));
    memset(&S, 0, sizeof(S));
    memset(&F, 0, sizeof(F));
    page->text = render(html, html_len, &L, &S, &F, opts, &page->reader, &page->text_len);
    page->links = L.v;
    page->nlinks = L.n;
    page->spans = S.v;
    page->nspans = S.n;
    page->forms = F.v;
    page->nforms = F.n;
    if (!page->text || L.failed || S.failed || F.failed) {
        pf_page_free(page);
        return NULL;
    }
    /* a trailing-newline trim may have cut the end of a span */
    {
        size_t k;
        for (k = 0; k < page->nlinks; k++)
            if (page->links[k].end > page->text_len) page->links[k].end = page->text_len;
        for (k = 0; k < page->nspans; k++)
            if (page->spans[k].end > page->text_len) page->spans[k].end = page->text_len;
    }
    return page;
}

PfPage *pf_render_page(const char *html, size_t html_len) {
    return pf_render_page_opts(html, html_len, 0);
}

void pf_page_free(PfPage *page) {
    size_t k;
    if (!page) return;
    for (k = 0; k < page->nlinks; k++) free(page->links[k].href);
    free(page->links);
    free(page->spans);
    for (k = 0; k < page->nforms; k++) form_free(&page->forms[k]);
    free(page->forms);
    free(page->text);
    free(page);
}

typedef struct { size_t off; size_t idx; } OffIdx;

static int cmp_off(const void *a, const void *b) {
    size_t x = ((const OffIdx *)a)->off, y = ((const OffIdx *)b)->off;
    return x < y ? -1 : x > y;
}

int pf_utf16_offsets(const PfPage *page, const size_t *byte_off,
                     unsigned long *u16_off, size_t n) {
    OffIdx *v;
    size_t k, b = 0;
    unsigned long u = 0;
    const unsigned char *t = (const unsigned char *)page->text;
    if (n == 0) return 0;
    v = (OffIdx *)malloc(n * sizeof(OffIdx));
    if (!v) return -1;
    for (k = 0; k < n; k++) { v[k].off = byte_off[k]; v[k].idx = k; }
    qsort(v, n, sizeof(OffIdx), cmp_off);
    for (k = 0; k < n; k++) {
        while (b < v[k].off && b < page->text_len) {
            unsigned char ch = t[b++];
            if ((ch & 0xC0) != 0x80) u += (ch >= 0xF0) ? 2 : 1;  /* 4-byte = surrogate pair */
        }
        u16_off[v[k].idx] = u;
    }
    free(v);
    return 0;
}

void pf_page_utf16_ranges(const PfPage *page, unsigned long *starts, unsigned long *lens) {
    /* Links are in document order and non-overlapping, so the byte offsets
     * start0 <= end0 <= start1 <= ... are non-decreasing: walk the text once. */
    size_t b = 0, k;
    unsigned long u = 0;
    const unsigned char *t = (const unsigned char *)page->text;
    for (k = 0; k < page->nlinks; k++) {
        size_t targets[2];
        unsigned long got[2];
        int m;
        targets[0] = page->links[k].start;
        targets[1] = page->links[k].end;
        for (m = 0; m < 2; m++) {
            while (b < targets[m] && b < page->text_len) {
                unsigned char ch = t[b++];
                if ((ch & 0xC0) != 0x80) u += (ch >= 0xF0) ? 2 : 1;  /* 4-byte = surrogate pair */
            }
            got[m] = u;
        }
        starts[k] = got[0];
        lens[k] = got[1] - got[0];
    }
}

char *pf_strip_html(const char *html, size_t html_len) {
    return render(html, html_len, NULL, NULL, NULL, 0, NULL, NULL);
}

void pf_extract_title(const char *html, size_t len, char *title_buf, size_t bufsz) {
    size_t i, ts = 0, te = len, n;
    int found = 0;
    title_buf[0] = '\0';
    for (i = 0; i < len; i++) {
        if (at(html, i, len, "<title>")) { ts = i + 7; found = 1; break; }
        if (at(html, i, len, "<title ")) {
            const char *gt = memchr(html + i, '>', len - i);
            if (gt) { ts = (size_t)(gt - html) + 1; found = 1; }
            break;
        }
    }
    if (!found) return;
    for (i = ts; i < len; i++) {
        if (at(html, i, len, "</title>")) { te = i; break; }
    }
    n = te - ts;
    if (n >= bufsz) n = bufsz - 1;
    memcpy(title_buf, html + ts, n);
    title_buf[n] = '\0';
}
