/* SPDX-License-Identifier: MIT
 * pocketfox_render — HTML-to-text rendering for PocketFox. See header.
 *
 * Every read of the input is bounded by html_len: the body handed in is a
 * byte buffer from the network and is not trusted to be NUL-terminated.
 */
#include "pocketfox_render.h"
#include <stdlib.h>
#include <string.h>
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

/* ---- tags --------------------------------------------------------------- */

/* If html+i begins an <a ...> open tag with an href attribute, copy the
 * (entity-decoded, trimmed) value into url. Returns 1 if an href was found. */
static int capture_href(const char *html, size_t i, size_t len, char *url, size_t urlsz) {
    const char *p, *end, *q;
    if (!at(html, i, len, "<a") || i + 2 >= len || !is_ws(html[i + 2])) return 0;
    end = memchr(html + i, '>', len - i);
    if (!end) return 0;
    for (p = html + i + 2; p + 4 <= end; p++) {
        /* "href" as a whole attribute name (not data-href) */
        if (!is_ws(p[-1]) || strncasecmp(p, "href", 4) != 0) continue;
        q = p + 4;
        while (q < end && is_ws(*q)) q++;
        if (q >= end || *q != '=') continue;
        q++;
        while (q < end && is_ws(*q)) q++;
        if (q < end && (*q == '"' || *q == '\'')) {
            char quote = *q++;
            p = q;
            q = memchr(p, quote, (size_t)(end - p));
            if (!q) q = end;
        } else {
            p = q;
            while (q < end && !is_ws(*q)) q++;
        }
        {
            size_t n = (size_t)(q - p);
            if (n >= urlsz) n = urlsz - 1;
            memcpy(url, p, n);
            url[n] = '\0';
        }
        decode_attr(url);
        /* trim surrounding whitespace */
        {
            char *s = url, *e;
            while (is_ws(*s)) s++;
            if (s != url) memmove(url, s, strlen(s) + 1);
            e = url + strlen(url);
            while (e > url && is_ws(e[-1])) *--e = '\0';
        }
        return url[0] != '\0';
    }
    return 0;
}

/* ---- the renderer ------------------------------------------------------- */

typedef struct {
    PfLink *v;
    size_t  n, cap;
    int     failed;
} Links;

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

/* links == NULL: plain-text mode, links shown inline as "text <URL>".
 * links != NULL: page mode, link spans recorded, no inline URLs. */
static char *render(const char *html, size_t html_len, Links *links, size_t *out_len) {
    Out o;
    size_t i;
    int in_tag = 0, in_script = 0, link_open = 0;
    size_t link_start = 0;
    char href[2048], next_href[2048];

    href[0] = '\0';
    /* 2x + slack: block-element expansion and inline URLs can make output
     * longer than the input; put() also refuses to write past cap. */
    o.cap = html_len * 2 + 64;
    o.buf = (char *)malloc(o.cap);
    o.j = 0;
    o.nl = 0;
    if (!o.buf) return NULL;

    for (i = 0; i < html_len; i++) {
        char c = html[i];

        if (at(html, i, html_len, "<script")) in_script = 1;
        if (at(html, i, html_len, "</script>")) { in_script = 0; i += 8; continue; }
        if (at(html, i, html_len, "<style")) in_script = 1;
        if (at(html, i, html_len, "</style>")) { in_script = 0; i += 7; continue; }

        if (c == '<') {
            if (at(html, i, html_len, "<br>") || at(html, i, html_len, "<br/") ||
                at(html, i, html_len, "<br ")) {
                put(&o, '\n');
            }
            if (at(html, i, html_len, "<p") || at(html, i, html_len, "<d")) {
                if (!last_is_nl(&o)) put(&o, '\n');
            }
            if (at(html, i, html_len, "<li") && i + 3 < html_len &&
                (html[i + 3] == '>' || is_ws(html[i + 3]))) {   /* not <link> */
                if (!last_is_nl(&o)) put(&o, '\n');
                puts_(&o, " - ");
            }
            if (at(html, i, html_len, "<h1") || at(html, i, html_len, "<h2") ||
                at(html, i, html_len, "<h3")) {
                if (!last_is_nl(&o)) put(&o, '\n');
                put(&o, '\n');
            }
            if (!in_script && capture_href(html, i, html_len, next_href, sizeof(next_href))) {
                if (links) {
                    /* An unclosed <a> ends where the next one starts, with its own href. */
                    if (link_open && o.j > link_start) links_add(links, link_start, o.j, href);
                    link_open = 1;
                    link_start = o.j;
                }
                memcpy(href, next_href, sizeof(href));
            }
            if (!in_script && at(html, i, html_len, "</a") && i + 3 < html_len &&
                (html[i + 3] == '>' || is_ws(html[i + 3])) && href[0]) {
                if (links) {
                    if (link_open) {
                        if (o.j == link_start) puts_(&o, "[link]");
                        links_add(links, link_start, o.j, href);
                        link_open = 0;
                    }
                } else {
                    put(&o, ' '); put(&o, '<'); puts_(&o, href); put(&o, '>');
                }
                href[0] = '\0';
            }
            in_tag = 1;
            continue;
        }
        if (c == '>') { in_tag = 0; continue; }

        if (!in_tag && !in_script) {
            if (c == '&') i = decode_entity(html, i, html_len, &o);
            else put(&o, (unsigned char)c);
        }
    }
    if (links && link_open && o.j > link_start) links_add(links, link_start, o.j, href);

    o.buf[o.j] = '\0';
    if (out_len) *out_len = o.j;
    return o.buf;
}

PfPage *pf_render_page(const char *html, size_t html_len) {
    Links L;
    PfPage *page = (PfPage *)calloc(1, sizeof(PfPage));
    if (!page) return NULL;
    memset(&L, 0, sizeof(L));
    page->text = render(html, html_len, &L, &page->text_len);
    if (!page->text || L.failed) {
        page->links = L.v;
        page->nlinks = L.n;
        pf_page_free(page);
        return NULL;
    }
    page->links = L.v;
    page->nlinks = L.n;
    return page;
}

void pf_page_free(PfPage *page) {
    size_t k;
    if (!page) return;
    for (k = 0; k < page->nlinks; k++) free(page->links[k].href);
    free(page->links);
    free(page->text);
    free(page);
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
    return render(html, html_len, NULL, NULL);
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
