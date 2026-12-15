/* SPDX-License-Identifier: MIT
 *
 * PocketFox DOM - engine-neutral HTML5 document tree (implementation)
 *
 * The only file in PocketFox that includes lexbor headers. See
 * pocketfox_dom.h for the contract and third_party/lexbor/SOURCE.txt for
 * where the parser came from.
 *
 * PfNode is lxb_dom_node_t and PfAttr is lxb_dom_attr_t, seen through an
 * opaque pointer; there is no wrapper object per node, so the tree costs no
 * extra memory. PfDoc is a small struct that owns the lexbor document plus
 * the lazily created CSS selector machinery.
 *
 * Plain C99: builds with gcc 4.0 -std=gnu99. Nothing here depends on byte
 * order (all multi-byte work is done a byte at a time).
 */

#include "pocketfox_dom.h"

#include <stdlib.h>
#include <string.h>

#include "lexbor/html/html.h"
#include "lexbor/html/encoding.h"
#include "lexbor/dom/dom.h"
#include "lexbor/css/css.h"
#include "lexbor/selectors/selectors.h"

typedef enum {
    PF_CS_UTF8 = 0,
    PF_CS_CP1252,
    PF_CS_UTF16LE,
    PF_CS_UTF16BE,
    PF_CS_UNSUPPORTED,   /* a real charset label we cannot decode */
    PF_CS_NONE           /* no label / empty label */
} PfCharset;

struct PfDoc {
    lxb_html_document_t *html;
    lxb_css_parser_t    *css;        /* created on first selector call */
    lxb_css_memory_t    *css_mem;    /* holds the parsed selector of the
                                        call in progress; emptied after it */
    lxb_selectors_t     *selectors;  /* created on first selector call */
    PfCharset            charset;
    int                  charset_unsupported;
};

#define PF_N(n)   ((lxb_dom_node_t *) (n))
#define PF_EL(n)  ((lxb_dom_element_t *) (n))
#define PF_OUT(n) ((PfNode *) (n))

/* ------------------------------------------------------------------------
 * Small helpers
 * --------------------------------------------------------------------- */

static int
pf_is_element(const PfNode *node)
{
    return node != NULL && PF_N(node)->type == LXB_DOM_NODE_TYPE_ELEMENT;
}

static int
pf_is_chardata(const PfNode *node)
{
    if (node == NULL) {
        return 0;
    }

    switch (PF_N(node)->type) {
        case LXB_DOM_NODE_TYPE_TEXT:
        case LXB_DOM_NODE_TYPE_CDATA_SECTION:
        case LXB_DOM_NODE_TYPE_COMMENT:
        case LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION:
            return 1;
        default:
            return 0;
    }
}

static int pf_utf8_valid(const unsigned char *p, size_t len);

static unsigned char
pf_lower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char) (c + 0x20) : c;
}

/* ASCII case-insensitive compare of a counted string with a C string. */
static int
pf_ieq(const unsigned char *a, size_t alen, const char *b)
{
    size_t i;

    if (strlen(b) != alen) {
        return 0;
    }

    for (i = 0; i < alen; i++) {
        if (pf_lower(a[i]) != pf_lower((unsigned char) b[i])) {
            return 0;
        }
    }

    return 1;
}

/*
 * Would this name survive a trip through the HTML serializer and parser?
 * Rejects the characters that end a tag or attribute name in HTML. Element
 * names must also start with an ASCII letter. (The DOM standard's
 * InvalidCharacterError covers the same cases.)
 */
static int
pf_name_ok(const char *name, size_t len, int is_tag)
{
    size_t i;

    if (len == 0 || !pf_utf8_valid((const unsigned char *) name, len)) {
        return 0;
    }

    if (is_tag && !((name[0] >= 'a' && name[0] <= 'z')
                    || (name[0] >= 'A' && name[0] <= 'Z')))
    {
        return 0;
    }

    for (i = 0; i < len; i++) {
        switch (name[i]) {
            case ' ': case '\t': case '\n': case '\r': case '\f':
            case '/': case '>': case '=': case '<': case '"': case '\'':
                return 0;
            default:
                break;
        }
    }

    return 1;
}

/* Next node in document order inside the subtree of root, or NULL. */
static lxb_dom_node_t *
pf_walk_next(lxb_dom_node_t *root, lxb_dom_node_t *node)
{
    if (node->first_child != NULL) {
        return node->first_child;
    }

    while (node != root) {
        if (node->next != NULL) {
            return node->next;
        }

        node = node->parent;

        if (node == NULL) {
            return NULL;
        }
    }

    return NULL;
}

/* A growable byte buffer, used for serialization. */
typedef struct {
    char   *data;
    size_t  len;
    size_t  cap;
    int     failed;
} PfBuf;

static int
pf_buf_add(PfBuf *b, const void *data, size_t len)
{
    if (b->failed) {
        return 0;
    }

    if (len > (size_t) -1 - b->len - 1) {
        b->failed = 1;
        return 0;
    }

    if (b->len + len + 1 > b->cap) {
        size_t ncap = (b->cap < 256) ? 256 : b->cap;
        char *ndata;

        while (ncap < b->len + len + 1) {
            if (ncap > (size_t) -1 / 2) {
                b->failed = 1;
                return 0;
            }
            ncap *= 2;
        }

        ndata = (char *) realloc(b->data, ncap);
        if (ndata == NULL) {
            b->failed = 1;
            return 0;
        }

        b->data = ndata;
        b->cap = ncap;
    }

    if (len != 0) {
        memcpy(b->data + b->len, data, len);
    }

    b->len += len;
    b->data[b->len] = '\0';

    return 1;
}

/* ------------------------------------------------------------------------
 * Character encoding: everything becomes valid UTF-8 before lexbor sees it
 * --------------------------------------------------------------------- */

/*
 * Length of the valid UTF-8 sequence at p (1..4), or 0 if the bytes at p are
 * not one: stray continuation byte, truncated sequence, overlong form,
 * UTF-16 surrogate, or above U+10FFFF.
 */
static size_t
pf_utf8_seq(const unsigned char *p, size_t left)
{
    unsigned char c = p[0];

    if (c < 0x80) {
        return 1;
    }

    if (c >= 0xC2 && c <= 0xDF) {
        if (left >= 2 && (p[1] & 0xC0) == 0x80) {
            return 2;
        }
        return 0;
    }

    if (c >= 0xE0 && c <= 0xEF) {
        if (left < 3 || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80) {
            return 0;
        }
        if (c == 0xE0 && p[1] < 0xA0) {
            return 0;                       /* overlong */
        }
        if (c == 0xED && p[1] > 0x9F) {
            return 0;                       /* surrogate */
        }
        return 3;
    }

    if (c >= 0xF0 && c <= 0xF4) {
        if (left < 4 || (p[1] & 0xC0) != 0x80 || (p[2] & 0xC0) != 0x80
            || (p[3] & 0xC0) != 0x80)
        {
            return 0;
        }
        if (c == 0xF0 && p[1] < 0x90) {
            return 0;                       /* overlong */
        }
        if (c == 0xF4 && p[1] > 0x8F) {
            return 0;                       /* above U+10FFFF */
        }
        return 4;
    }

    return 0;
}

static int
pf_utf8_valid(const unsigned char *p, size_t len)
{
    size_t i = 0, n;

    while (i < len) {
        if (p[i] < 0x80) {
            i++;
            continue;
        }

        n = pf_utf8_seq(p + i, len - i);
        if (n == 0) {
            return 0;
        }

        i += n;
    }

    return 1;
}

/* Write one code point as UTF-8; returns the byte count (1..4). */
static size_t
pf_utf8_put(unsigned char *out, unsigned long cp)
{
    if (cp < 0x80) {
        out[0] = (unsigned char) cp;
        return 1;
    }

    if (cp < 0x800) {
        out[0] = (unsigned char) (0xC0 | (cp >> 6));
        out[1] = (unsigned char) (0x80 | (cp & 0x3F));
        return 2;
    }

    if (cp < 0x10000) {
        out[0] = (unsigned char) (0xE0 | (cp >> 12));
        out[1] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
        out[2] = (unsigned char) (0x80 | (cp & 0x3F));
        return 3;
    }

    out[0] = (unsigned char) (0xF0 | (cp >> 18));
    out[1] = (unsigned char) (0x80 | ((cp >> 12) & 0x3F));
    out[2] = (unsigned char) (0x80 | ((cp >> 6) & 0x3F));
    out[3] = (unsigned char) (0x80 | (cp & 0x3F));
    return 4;
}

/*
 * Length of the invalid run at p (>= 1): a lead byte plus the continuation
 * bytes that could still have been part of its sequence (the "maximal
 * subpart"), so it becomes ONE U+FFFD, as the WHATWG UTF-8 decoder does.
 */
static size_t
pf_utf8_bad_len(const unsigned char *p, size_t len)
{
    unsigned char c = p[0], lo = 0x80, hi = 0xBF;
    size_t need, k;

    if (c >= 0xC2 && c <= 0xDF)      need = 1;
    else if (c >= 0xE0 && c <= 0xEF) need = 2;
    else if (c >= 0xF0 && c <= 0xF4) need = 3;
    else                             return 1;

    if (c == 0xE0) lo = 0xA0;
    else if (c == 0xED) hi = 0x9F;
    else if (c == 0xF0) lo = 0x90;
    else if (c == 0xF4) hi = 0x8F;

    for (k = 1; k <= need && k < len; k++) {
        if (p[k] < lo || p[k] > hi) {
            break;
        }
        lo = 0x80;
        hi = 0xBF;
    }
    return k > need ? 1 : k;   /* never swallow a run the validator rejected for another reason */
}

/*
 * Copy UTF-8, replacing each invalid run (see pf_utf8_bad_len) with
 * U+FFFD. Returns a malloc'd buffer (NUL-terminated) or NULL when out of
 * memory.
 */
static unsigned char *
pf_utf8_repair(const unsigned char *p, size_t len, size_t *out_len)
{
    size_t i, n, need = 0;
    unsigned char *out, *o;

    for (i = 0; i < len; ) {
        n = pf_utf8_seq(p + i, len - i);
        if (n == 0) {
            if (need > (size_t) -1 - 8) {
                return NULL;
            }
            need += 3;
            i += pf_utf8_bad_len(p + i, len - i);
        }
        else {
            need += n;
            i += n;
        }
    }

    out = (unsigned char *) malloc(need + 1);
    if (out == NULL) {
        return NULL;
    }

    o = out;

    for (i = 0; i < len; ) {
        n = pf_utf8_seq(p + i, len - i);
        if (n == 0) {
            *o++ = 0xEF; *o++ = 0xBF; *o++ = 0xBD;
            i += pf_utf8_bad_len(p + i, len - i);
        }
        else {
            memcpy(o, p + i, n);
            o += n;
            i += n;
        }
    }

    *o = '\0';
    *out_len = need;

    return out;
}

/* windows-1252 bytes 0x80..0x9F, as the WHATWG Encoding standard maps them
 * (the five unassigned bytes map to the C1 control with the same number). */
static const unsigned short pf_cp1252_high[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
};

static unsigned char *
pf_decode_cp1252(const unsigned char *p, size_t len, size_t *out_len)
{
    size_t i, need = 0;
    unsigned char *out, *o;

    for (i = 0; i < len; i++) {
        unsigned char c = p[i];
        size_t add;

        if (c < 0x80) {
            add = 1;
        }
        else if (c >= 0xA0) {
            add = 2;
        }
        else {
            add = (pf_cp1252_high[c - 0x80] < 0x800) ? 2 : 3;
        }

        if (need > (size_t) -1 - 8) {
            return NULL;
        }
        need += add;
    }

    out = (unsigned char *) malloc(need + 1);
    if (out == NULL) {
        return NULL;
    }

    o = out;

    for (i = 0; i < len; i++) {
        unsigned char c = p[i];

        if (c < 0x80) {
            *o++ = c;
        }
        else if (c >= 0xA0) {
            o += pf_utf8_put(o, c);
        }
        else {
            o += pf_utf8_put(o, pf_cp1252_high[c - 0x80]);
        }
    }

    *o = '\0';
    *out_len = need;

    return out;
}

/* UTF-16 to UTF-8. big != 0 means big-endian input. Unpaired surrogates and
 * a trailing odd byte become U+FFFD. */
static unsigned char *
pf_decode_utf16(const unsigned char *p, size_t len, int big, size_t *out_len)
{
    size_t i, units = len / 2;
    unsigned char *out, *o;

    /* Worst case: 3 bytes per 16-bit unit, plus 3 for a trailing odd byte. */
    if (units > ((size_t) -1 - 8) / 3) {
        return NULL;
    }

    out = (unsigned char *) malloc(units * 3 + 4);
    if (out == NULL) {
        return NULL;
    }

    o = out;

    for (i = 0; i < units; i++) {
        unsigned long u, u2;

        u = big ? (((unsigned long) p[2 * i] << 8) | p[2 * i + 1])
                : (((unsigned long) p[2 * i + 1] << 8) | p[2 * i]);

        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < units) {
            u2 = big ? (((unsigned long) p[2 * i + 2] << 8) | p[2 * i + 3])
                     : (((unsigned long) p[2 * i + 3] << 8) | p[2 * i + 2]);

            if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                u = 0x10000 + ((u - 0xD800) << 10) + (u2 - 0xDC00);
                i++;
            }
            else {
                u = 0xFFFD;
            }
        }
        else if (u >= 0xD800 && u <= 0xDFFF) {
            u = 0xFFFD;
        }

        o += pf_utf8_put(o, u);
    }

    if (len & 1) {
        o += pf_utf8_put(o, 0xFFFD);
    }

    *o = '\0';
    *out_len = (size_t) (o - out);

    return out;
}

/* Map a charset label to a decoder. from_meta: the label came from a <meta>
 * tag, where the HTML standard says a UTF-16 label really means UTF-8 (the
 * tag could not have been read otherwise). */
static PfCharset
pf_charset_from_label(const unsigned char *s, size_t len, int from_meta)
{
    static const char *const utf8_names[] = {
        "utf-8", "utf8", "unicode-1-1-utf-8", "unicode11utf8",
        "unicode20utf8", "x-unicode20utf8", NULL
    };
    static const char *const cp1252_names[] = {
        "windows-1252", "cp1252", "x-cp1252", "iso-8859-1", "iso8859-1",
        "iso_8859-1", "iso88591", "iso_8859-1:1987", "iso-ir-100", "latin1",
        "l1", "cp819", "ibm819", "csisolatin1", "us-ascii", "ascii",
        "ansi_x3.4-1968", "x-user-defined", NULL
    };
    size_t i;

    while (len != 0 && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r'
                        || *s == '\f' || *s == '"' || *s == '\''))
    {
        s++;
        len--;
    }

    while (len != 0 && (s[len - 1] == ' ' || s[len - 1] == '\t'
                        || s[len - 1] == '\n' || s[len - 1] == '\r'
                        || s[len - 1] == '\f' || s[len - 1] == '"'
                        || s[len - 1] == '\''))
    {
        len--;
    }

    if (len == 0) {
        return PF_CS_NONE;
    }

    for (i = 0; utf8_names[i] != NULL; i++) {
        if (pf_ieq(s, len, utf8_names[i])) {
            return PF_CS_UTF8;
        }
    }

    for (i = 0; cp1252_names[i] != NULL; i++) {
        if (pf_ieq(s, len, cp1252_names[i])) {
            return PF_CS_CP1252;
        }
    }

    if (pf_ieq(s, len, "utf-16le") || pf_ieq(s, len, "utf-16")
        || pf_ieq(s, len, "ucs-2") || pf_ieq(s, len, "unicode")
        || pf_ieq(s, len, "csunicode") || pf_ieq(s, len, "iso-10646-ucs-2")
        || pf_ieq(s, len, "unicodefeff"))
    {
        return from_meta ? PF_CS_UTF8 : PF_CS_UTF16LE;
    }

    if (pf_ieq(s, len, "utf-16be") || pf_ieq(s, len, "unicodefffe")) {
        return from_meta ? PF_CS_UTF8 : PF_CS_UTF16BE;
    }

    return PF_CS_UNSUPPORTED;
}

/* Look for <meta charset> in the first 1024 bytes. */
static PfCharset
pf_charset_from_meta(const unsigned char *p, size_t len)
{
    lxb_html_encoding_t em;
    const lxb_char_t *name;
    size_t name_len = 0;
    PfCharset cs = PF_CS_NONE;

    if (len > 1024) {
        len = 1024;
    }

    if (len == 0) {
        return PF_CS_NONE;
    }

    memset(&em, 0, sizeof(em));   /* destroy after a failed init must see NULLs */
    if (lxb_html_encoding_init(&em) != LXB_STATUS_OK) {
        (void) lxb_html_encoding_destroy(&em, false);
        return PF_CS_NONE;
    }

    name = lxb_html_encoding_prescan(&em, p, p + len, &name_len);
    if (name != NULL && name_len != 0) {
        cs = pf_charset_from_label(name, name_len, 1);
    }

    (void) lxb_html_encoding_destroy(&em, false);

    return cs;
}

/*
 * Decide the encoding and return UTF-8.
 *
 * On return (*out, *out_len) is the text to parse. If *owned is not NULL it is
 * a malloc'd buffer the caller must free (otherwise *out points into the
 * input). Returns 0 only when out of memory.
 */
static int
pf_decode_input(const unsigned char *in, size_t len, const char *hint,
                const unsigned char **out, size_t *out_len,
                unsigned char **owned, PfCharset *used, int *unsupported)
{
    PfCharset cs = PF_CS_NONE;

    *owned = NULL;
    *unsupported = 0;

    /* 1. Byte order mark wins over everything. */
    if (len >= 3 && in[0] == 0xEF && in[1] == 0xBB && in[2] == 0xBF) {
        cs = PF_CS_UTF8;
        in += 3;
        len -= 3;
    }
    else if (len >= 2 && in[0] == 0xFF && in[1] == 0xFE) {
        cs = PF_CS_UTF16LE;
        in += 2;
        len -= 2;
    }
    else if (len >= 2 && in[0] == 0xFE && in[1] == 0xFF) {
        cs = PF_CS_UTF16BE;
        in += 2;
        len -= 2;
    }

    /* 2. The HTTP header. */
    if (cs == PF_CS_NONE && hint != NULL) {
        cs = pf_charset_from_label((const unsigned char *) hint,
                                   strlen(hint), 0);
    }

    /* 3. <meta charset>. */
    if (cs == PF_CS_NONE) {
        cs = pf_charset_from_meta(in, len);
    }

    /* 4. Guess. */
    if (cs == PF_CS_UNSUPPORTED) {
        *unsupported = 1;
        cs = PF_CS_NONE;
    }

    if (cs == PF_CS_NONE) {
        cs = pf_utf8_valid(in, len) ? PF_CS_UTF8 : PF_CS_CP1252;
    }

    *used = cs;

    switch (cs) {
        case PF_CS_UTF8:
            if (pf_utf8_valid(in, len)) {
                *out = in;
                *out_len = len;
                return 1;
            }
            *owned = pf_utf8_repair(in, len, out_len);
            break;

        case PF_CS_UTF16LE:
            *owned = pf_decode_utf16(in, len, 0, out_len);
            break;

        case PF_CS_UTF16BE:
            *owned = pf_decode_utf16(in, len, 1, out_len);
            break;

        default:
            *owned = pf_decode_cp1252(in, len, out_len);
            break;
    }

    if (*owned == NULL) {
        return 0;
    }

    *out = *owned;

    return 1;
}

/*
 * Make caller-supplied text safe to store: returns the text to use. When the
 * input is already valid UTF-8 it is returned as is and *tmp is NULL;
 * otherwise *tmp is a repaired malloc'd copy to free afterwards. Returns
 * NULL only when out of memory.
 */
static const lxb_char_t *
pf_clean_text(const char *text, size_t len, size_t *out_len,
              unsigned char **tmp)
{
    static const lxb_char_t empty[1] = { 0 };

    *tmp = NULL;

    if (text == NULL || len == 0) {
        *out_len = 0;
        return empty;
    }

    if (pf_utf8_valid((const unsigned char *) text, len)) {
        *out_len = len;
        return (const lxb_char_t *) text;
    }

    *tmp = pf_utf8_repair((const unsigned char *) text, len, out_len);

    return *tmp;
}

/* ------------------------------------------------------------------------
 * Document
 * --------------------------------------------------------------------- */

PfDoc *
pf_dom_parse(const char *html, size_t len, const char *charset_hint)
{
    return pf_dom_parse_ex(html, len, charset_hint, 0);
}

PfDoc *
pf_dom_parse_ex(const char *html, size_t len, const char *charset_hint,
                unsigned flags)
{
    static const unsigned char empty[1] = { 0 };
    PfDoc *doc;
    const unsigned char *text = empty;
    unsigned char *owned = NULL;
    size_t text_len = 0;
    lxb_status_t status;

    if (html == NULL) {
        html = (const char *) empty;
        len = 0;
    }

    doc = (PfDoc *) calloc(1, sizeof(PfDoc));
    if (doc == NULL) {
        return NULL;
    }

    if (!pf_decode_input((const unsigned char *) html, len, charset_hint,
                         &text, &text_len, &owned, &doc->charset,
                         &doc->charset_unsupported))
    {
        free(doc);
        return NULL;
    }

    doc->html = lxb_html_document_create();
    if (doc->html == NULL) {
        free(owned);
        free(doc);
        return NULL;
    }

    /* Lets pf_node_doc() get from any node back to its PfDoc. */
    doc->html->dom_document.user = doc;

    if (flags & PF_DOM_PARSE_SCRIPTING) {
        lxb_html_document_scripting_set(doc->html, true);
    }

    status = lxb_html_document_parse(doc->html, text, text_len);

    free(owned);

    if (status != LXB_STATUS_OK) {
        pf_dom_free(doc);
        return NULL;
    }

    return doc;
}

void
pf_dom_free(PfDoc *doc)
{
    if (doc == NULL) {
        return;
    }

    if (doc->selectors != NULL) {
        (void) lxb_selectors_destroy(doc->selectors, true);
    }

    if (doc->css != NULL) {
        (void) lxb_css_parser_destroy(doc->css, true);
    }

    if (doc->css_mem != NULL) {
        (void) lxb_css_memory_destroy(doc->css_mem, true);
    }

    if (doc->html != NULL) {
        (void) lxb_html_document_destroy(doc->html);
    }

    free(doc);
}

const char *
pf_dom_charset(const PfDoc *doc)
{
    if (doc == NULL) {
        return "utf-8";
    }

    switch (doc->charset) {
        case PF_CS_CP1252:  return "windows-1252";
        case PF_CS_UTF16LE: return "utf-16le";
        case PF_CS_UTF16BE: return "utf-16be";
        default:            return "utf-8";
    }
}

int
pf_dom_charset_unsupported(const PfDoc *doc)
{
    return (doc != NULL) ? doc->charset_unsupported : 0;
}

PfNode *
pf_dom_document(PfDoc *doc)
{
    if (doc == NULL) {
        return NULL;
    }

    return PF_OUT(&doc->html->dom_document.node);
}

PfNode *
pf_dom_root(PfDoc *doc)
{
    lxb_dom_node_t *n;

    if (doc == NULL) {
        return NULL;
    }

    /* Walk instead of trusting a cached pointer: scripts may have replaced
     * the root element. */
    for (n = doc->html->dom_document.node.first_child; n != NULL; n = n->next)
    {
        if (n->type == LXB_DOM_NODE_TYPE_ELEMENT) {
            return PF_OUT(n);
        }
    }

    return NULL;
}

static PfNode *
pf_root_child(PfDoc *doc, const char *tag)
{
    lxb_dom_node_t *root = PF_N(pf_dom_root(doc));
    lxb_dom_node_t *n;

    if (root == NULL) {
        return NULL;
    }

    for (n = root->first_child; n != NULL; n = n->next) {
        if (pf_node_is(PF_OUT(n), tag)) {
            return PF_OUT(n);
        }
    }

    return NULL;
}

PfNode *
pf_dom_head(PfDoc *doc)
{
    return pf_root_child(doc, "head");
}

PfNode *
pf_dom_body(PfDoc *doc)
{
    return pf_root_child(doc, "body");
}

PfDoc *
pf_node_doc(const PfNode *node)
{
    const lxb_dom_node_t *n = PF_N(node);

    if (n == NULL) {
        return NULL;
    }

    if (n->type == LXB_DOM_NODE_TYPE_DOCUMENT) {
        return (PfDoc *) ((const lxb_dom_document_t *) n)->user;
    }

    if (n->owner_document == NULL) {
        return NULL;
    }

    return (PfDoc *) n->owner_document->user;
}

/* ------------------------------------------------------------------------
 * Tree walking
 * --------------------------------------------------------------------- */

PfNodeType
pf_node_type(const PfNode *node)
{
    if (node == NULL) {
        return PF_NODE_UNKNOWN;
    }

    switch (PF_N(node)->type) {
        case LXB_DOM_NODE_TYPE_ELEMENT:                return PF_NODE_ELEMENT;
        case LXB_DOM_NODE_TYPE_TEXT:                   return PF_NODE_TEXT;
        case LXB_DOM_NODE_TYPE_CDATA_SECTION:          return PF_NODE_CDATA;
        case LXB_DOM_NODE_TYPE_PROCESSING_INSTRUCTION: return PF_NODE_PI;
        case LXB_DOM_NODE_TYPE_COMMENT:                return PF_NODE_COMMENT;
        case LXB_DOM_NODE_TYPE_DOCUMENT:               return PF_NODE_DOCUMENT;
        case LXB_DOM_NODE_TYPE_DOCUMENT_TYPE:          return PF_NODE_DOCTYPE;
        case LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT:      return PF_NODE_FRAGMENT;
        default:                                       return PF_NODE_UNKNOWN;
    }
}

PfNode *
pf_node_parent(const PfNode *node)
{
    return (node != NULL) ? PF_OUT(PF_N(node)->parent) : NULL;
}

PfNode *
pf_node_first_child(const PfNode *node)
{
    return (node != NULL) ? PF_OUT(PF_N(node)->first_child) : NULL;
}

PfNode *
pf_node_last_child(const PfNode *node)
{
    return (node != NULL) ? PF_OUT(PF_N(node)->last_child) : NULL;
}

PfNode *
pf_node_next_sibling(const PfNode *node)
{
    return (node != NULL) ? PF_OUT(PF_N(node)->next) : NULL;
}

PfNode *
pf_node_prev_sibling(const PfNode *node)
{
    return (node != NULL) ? PF_OUT(PF_N(node)->prev) : NULL;
}

const char *
pf_node_tag(const PfNode *node)
{
    if (!pf_is_element(node)) {
        return NULL;
    }

    return (const char *) lxb_dom_element_local_name(PF_EL(node), NULL);
}

int
pf_node_is(const PfNode *node, const char *tag)
{
    const char *name;

    if (tag == NULL) {
        return 0;
    }

    name = pf_node_tag(node);

    return name != NULL && strcmp(name, tag) == 0;
}

void *
pf_node_user(const PfNode *node)
{
    return (node != NULL) ? PF_N(node)->user : NULL;
}

void
pf_node_set_user(PfNode *node, void *user)
{
    if (node != NULL) {
        PF_N(node)->user = user;
    }
}

/* ------------------------------------------------------------------------
 * Attributes
 * --------------------------------------------------------------------- */

const char *
pf_attr_get(const PfNode *el, const char *name, size_t *len)
{
    lxb_dom_attr_t *attr;

    if (len != NULL) {
        *len = 0;
    }

    if (!pf_is_element(el) || name == NULL) {
        return NULL;
    }

    attr = lxb_dom_element_attr_by_name(PF_EL(el), (const lxb_char_t *) name,
                                        strlen(name));
    if (attr == NULL) {
        return NULL;
    }

    return pf_attr_value((const PfAttr *) attr, len);
}

int
pf_attr_has(const PfNode *el, const char *name)
{
    return pf_attr_get(el, name, NULL) != NULL;
}

PfDomStatus
pf_attr_set(PfNode *el, const char *name, const char *value, size_t value_len)
{
    const lxb_char_t *text;
    unsigned char *tmp;
    size_t text_len, name_len;
    lxb_dom_attr_t *attr;

    if (el == NULL || name == NULL || name[0] == '\0') {
        return PF_DOM_ERR_ARG;
    }

    if (!pf_is_element(el)) {
        return PF_DOM_ERR_TYPE;
    }

    name_len = strlen(name);

    if (!pf_name_ok(name, name_len, 0)) {
        return PF_DOM_ERR_ARG;
    }

    text = pf_clean_text(value, value_len, &text_len, &tmp);
    if (text == NULL) {
        return PF_DOM_ERR_MEMORY;
    }

    attr = lxb_dom_element_set_attribute(PF_EL(el), (const lxb_char_t *) name,
                                         name_len, text, text_len);
    free(tmp);

    return (attr != NULL) ? PF_DOM_OK : PF_DOM_ERR_MEMORY;
}

PfDomStatus
pf_attr_remove(PfNode *el, const char *name)
{
    if (el == NULL || name == NULL) {
        return PF_DOM_ERR_ARG;
    }

    if (!pf_is_element(el)) {
        return PF_DOM_ERR_TYPE;
    }

    if (lxb_dom_element_remove_attribute(PF_EL(el), (const lxb_char_t *) name,
                                         strlen(name)) != LXB_STATUS_OK)
    {
        return PF_DOM_ERR_INTERNAL;
    }

    return PF_DOM_OK;
}

PfAttr *
pf_attr_first(const PfNode *el)
{
    if (!pf_is_element(el)) {
        return NULL;
    }

    return (PfAttr *) lxb_dom_element_first_attribute(PF_EL(el));
}

PfAttr *
pf_attr_next(const PfAttr *attr)
{
    if (attr == NULL) {
        return NULL;
    }

    return (PfAttr *) lxb_dom_element_next_attribute((lxb_dom_attr_t *) attr);
}

const char *
pf_attr_name(const PfAttr *attr, size_t *len)
{
    if (attr == NULL) {
        if (len != NULL) {
            *len = 0;
        }
        return NULL;
    }

    return (const char *) lxb_dom_attr_qualified_name(
                                         (const lxb_dom_attr_t *) attr, len);
}

const char *
pf_attr_value(const PfAttr *attr, size_t *len)
{
    const lxb_char_t *value;
    size_t value_len = 0;

    if (len != NULL) {
        *len = 0;
    }

    if (attr == NULL) {
        return "";
    }

    value = lxb_dom_attr_value((lxb_dom_attr_t *) attr, &value_len);
    if (value == NULL) {
        return "";
    }

    if (len != NULL) {
        *len = value_len;
    }

    return (const char *) value;
}

/* ------------------------------------------------------------------------
 * Text
 * --------------------------------------------------------------------- */

const char *
pf_node_data(const PfNode *node, size_t *len)
{
    const lxb_dom_character_data_t *cd;

    if (len != NULL) {
        *len = 0;
    }

    if (!pf_is_chardata(node)) {
        return NULL;
    }

    cd = (const lxb_dom_character_data_t *) node;

    if (cd->data.data == NULL) {
        return "";
    }

    if (len != NULL) {
        *len = cd->data.length;
    }

    return (const char *) cd->data.data;
}

PfDomStatus
pf_node_set_data(PfNode *node, const char *data, size_t len)
{
    const lxb_char_t *text;
    unsigned char *tmp;
    size_t text_len;
    lxb_status_t status;

    if (node == NULL) {
        return PF_DOM_ERR_ARG;
    }

    if (!pf_is_chardata(node)) {
        return PF_DOM_ERR_TYPE;
    }

    text = pf_clean_text(data, len, &text_len, &tmp);
    if (text == NULL) {
        return PF_DOM_ERR_MEMORY;
    }

    status = lxb_dom_node_text_content_set(PF_N(node), text, text_len);
    free(tmp);

    return (status == LXB_STATUS_OK) ? PF_DOM_OK : PF_DOM_ERR_MEMORY;
}

static int
pf_is_text_like(const lxb_dom_node_t *n)
{
    return n->type == LXB_DOM_NODE_TYPE_TEXT
           || n->type == LXB_DOM_NODE_TYPE_CDATA_SECTION;
}

char *
pf_node_text_content(const PfNode *node, size_t *len)
{
    lxb_dom_node_t *root = PF_N(node);
    lxb_dom_node_t *n;
    size_t total = 0, part;
    const char *data;
    char *out, *o;

    if (len != NULL) {
        *len = 0;
    }

    if (root == NULL) {
        return NULL;
    }

    if (pf_is_chardata(node)) {
        data = pf_node_data(node, &total);

        out = (char *) malloc(total + 1);
        if (out == NULL) {
            return NULL;
        }

        memcpy(out, data, total);
        out[total] = '\0';

        if (len != NULL) {
            *len = total;
        }

        return out;
    }

    if (root->type != LXB_DOM_NODE_TYPE_ELEMENT
        && root->type != LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT)
    {
        return NULL;
    }

    for (n = pf_walk_next(root, root); n != NULL; n = pf_walk_next(root, n)) {
        if (pf_is_text_like(n)) {
            (void) pf_node_data(PF_OUT(n), &part);

            if (total > (size_t) -1 - part - 1) {
                return NULL;
            }
            total += part;
        }
    }

    out = (char *) malloc(total + 1);
    if (out == NULL) {
        return NULL;
    }

    o = out;

    for (n = pf_walk_next(root, root); n != NULL; n = pf_walk_next(root, n)) {
        if (pf_is_text_like(n)) {
            data = pf_node_data(PF_OUT(n), &part);
            memcpy(o, data, part);
            o += part;
        }
    }

    *o = '\0';

    if (len != NULL) {
        *len = total;
    }

    return out;
}

/*
 * Detach (not destroy) every child: a script may still hold the old nodes
 * (`const old = el.firstChild; el.innerHTML = ""; old.textContent`), so they
 * must stay valid, user slots included. Their memory belongs to the
 * document's pools and is reclaimed by pf_dom_free() (or pf_node_destroy()).
 */
static void
pf_detach_children(lxb_dom_node_t *parent)
{
    while (parent->first_child != NULL) {
        lxb_dom_node_remove(parent->first_child);
    }
}

PfDomStatus
pf_node_set_text_content(PfNode *node, const char *text, size_t len)
{
    lxb_dom_node_t *n = PF_N(node);
    const lxb_char_t *clean;
    unsigned char *tmp;
    size_t clean_len;
    lxb_status_t status;

    if (n == NULL) {
        return PF_DOM_ERR_ARG;
    }

    if (pf_is_chardata(node)) {
        return pf_node_set_data(node, text, len);
    }

    if (n->type != LXB_DOM_NODE_TYPE_ELEMENT
        && n->type != LXB_DOM_NODE_TYPE_DOCUMENT_FRAGMENT)
    {
        return PF_DOM_ERR_TYPE;
    }

    if (text == NULL || len == 0) {
        pf_detach_children(n);
        return PF_DOM_OK;
    }

    clean = pf_clean_text(text, len, &clean_len, &tmp);
    if (clean == NULL) {
        return PF_DOM_ERR_MEMORY;
    }

    pf_detach_children(n);   /* lexbor's setter would destroy them */
    status = lxb_dom_node_text_content_set(n, clean, clean_len);
    free(tmp);

    return (status == LXB_STATUS_OK) ? PF_DOM_OK : PF_DOM_ERR_MEMORY;
}

/* ------------------------------------------------------------------------
 * Creating and moving nodes
 * --------------------------------------------------------------------- */

PfNode *
pf_dom_create_element(PfDoc *doc, const char *tag)
{
    size_t len;

    if (doc == NULL || tag == NULL || tag[0] == '\0') {
        return NULL;
    }

    len = strlen(tag);

    if (!pf_name_ok(tag, len, 1)) {
        return NULL;
    }

    return PF_OUT(lxb_dom_document_create_element(&doc->html->dom_document,
                                                  (const lxb_char_t *) tag,
                                                  len, NULL));
}

PfNode *
pf_dom_create_text(PfDoc *doc, const char *text, size_t len)
{
    const lxb_char_t *clean;
    unsigned char *tmp;
    size_t clean_len;
    lxb_dom_text_t *node;

    if (doc == NULL) {
        return NULL;
    }

    clean = pf_clean_text(text, len, &clean_len, &tmp);
    if (clean == NULL) {
        return NULL;
    }

    node = lxb_dom_document_create_text_node(&doc->html->dom_document,
                                             clean, clean_len);
    free(tmp);

    return PF_OUT(node);
}

PfNode *
pf_dom_create_comment(PfDoc *doc, const char *text, size_t len)
{
    const lxb_char_t *clean;
    unsigned char *tmp;
    size_t clean_len;
    lxb_dom_comment_t *node;

    if (doc == NULL) {
        return NULL;
    }

    clean = pf_clean_text(text, len, &clean_len, &tmp);
    if (clean == NULL) {
        return NULL;
    }

    node = lxb_dom_document_create_comment(&doc->html->dom_document,
                                           clean, clean_len);
    free(tmp);

    return PF_OUT(node);
}

PfNode *
pf_dom_create_fragment(PfDoc *doc)
{
    if (doc == NULL) {
        return NULL;
    }

    return PF_OUT(lxb_dom_document_create_document_fragment(
                                                 &doc->html->dom_document));
}

static PfDomStatus
pf_status_from_exception(lxb_dom_exception_code_t code)
{
    switch (code) {
        case LXB_DOM_EXCEPTION_OK:
            return PF_DOM_OK;
        case LXB_DOM_EXCEPTION_HIERARCHY_REQUEST_ERR:
            return PF_DOM_ERR_HIERARCHY;
        case LXB_DOM_EXCEPTION_NOT_FOUND_ERR:
            return PF_DOM_ERR_NOT_FOUND;
        case LXB_DOM_EXCEPTION_WRONG_DOCUMENT_ERR:
            return PF_DOM_ERR_WRONG_DOC;
        default:
            return PF_DOM_ERR_INTERNAL;
    }
}

PfDomStatus
pf_node_insert_before(PfNode *parent, PfNode *child, PfNode *ref)
{
    if (parent == NULL || child == NULL) {
        return PF_DOM_ERR_ARG;
    }

    /* Nodes are allocated from their document's pool, so a node can never
     * move to another document; import (clone) it instead. */
    if (pf_node_doc(parent) != pf_node_doc(child)
        || (ref != NULL && pf_node_doc(ref) != pf_node_doc(parent)))
    {
        return PF_DOM_ERR_WRONG_DOC;
    }

    /* insertBefore(x, x) is a no-op in the DOM standard: the node is put
     * back where it already is. */
    if (ref == child) {
        if (PF_N(child)->parent != PF_N(parent)) {
            return PF_DOM_ERR_NOT_FOUND;
        }
        return PF_DOM_OK;
    }

    return pf_status_from_exception(
              lxb_dom_node_pre_insert(PF_N(parent), PF_N(child), PF_N(ref)));
}

PfDomStatus
pf_node_append_child(PfNode *parent, PfNode *child)
{
    return pf_node_insert_before(parent, child, NULL);
}

PfDomStatus
pf_node_remove_child(PfNode *parent, PfNode *child)
{
    if (parent == NULL || child == NULL) {
        return PF_DOM_ERR_ARG;
    }

    if (PF_N(child)->parent != PF_N(parent)) {
        return PF_DOM_ERR_NOT_FOUND;
    }

    lxb_dom_node_remove(PF_N(child));

    return PF_DOM_OK;
}

void
pf_node_remove(PfNode *node)
{
    if (node != NULL && PF_N(node)->parent != NULL) {
        lxb_dom_node_remove(PF_N(node));
    }
}

void
pf_node_destroy(PfNode *node)
{
    lxb_dom_node_t *n = PF_N(node);

    if (n == NULL || n->type == LXB_DOM_NODE_TYPE_DOCUMENT) {
        return;
    }

    if (n->parent != NULL) {
        lxb_dom_node_remove(n);
    }

    (void) lxb_dom_node_destroy_deep(n);
}

PfNode *
pf_node_clone(const PfNode *node, int deep)
{
    lxb_dom_node_t *src = PF_N(node);
    lxb_dom_node_t *copy, *n;

    if (src == NULL || src->type == LXB_DOM_NODE_TYPE_DOCUMENT) {
        return NULL;
    }

    copy = lxb_dom_node_clone(src, deep != 0);
    if (copy == NULL) {
        return NULL;
    }

    /* lexbor copies the user pointer; a clone must not share JS wrappers. */
    for (n = copy; n != NULL; n = pf_walk_next(copy, n)) {
        n->user = NULL;
    }

    return PF_OUT(copy);
}

/* ------------------------------------------------------------------------
 * HTML in and out
 * --------------------------------------------------------------------- */

PfDomStatus
pf_node_set_inner_html(PfNode *el, const char *html, size_t len)
{
    const lxb_char_t *clean;
    unsigned char *tmp;
    size_t clean_len;
    lxb_html_element_t *res;

    if (el == NULL) {
        return PF_DOM_ERR_ARG;
    }

    if (!pf_is_element(el)) {
        return PF_DOM_ERR_TYPE;
    }

    clean = pf_clean_text(html, len, &clean_len, &tmp);
    if (clean == NULL) {
        return PF_DOM_ERR_MEMORY;
    }

    pf_detach_children(PF_N(el));  /* lexbor's setter would destroy them */
    res = lxb_html_element_inner_html_set((lxb_html_element_t *) el,
                                          clean, clean_len);
    free(tmp);

    return (res != NULL) ? PF_DOM_OK : PF_DOM_ERR_MEMORY;
}

static lxb_status_t
pf_serialize_cb(const lxb_char_t *data, size_t len, void *ctx)
{
    return pf_buf_add((PfBuf *) ctx, data, len)
           ? LXB_STATUS_OK : LXB_STATUS_ERROR_MEMORY_ALLOCATION;
}

static char *
pf_serialize(const PfNode *node, int outer, size_t *len)
{
    PfBuf buf;
    lxb_status_t status;

    if (len != NULL) {
        *len = 0;
    }

    if (node == NULL) {
        return NULL;
    }

    memset(&buf, 0, sizeof(buf));

    /* Make sure an empty result is still an allocated "" string. */
    if (!pf_buf_add(&buf, "", 0)) {
        return NULL;
    }

    if (outer) {
        status = lxb_html_serialize_tree_cb(PF_N(node), pf_serialize_cb, &buf);
    }
    else {
        status = lxb_html_serialize_deep_cb(PF_N(node), pf_serialize_cb, &buf);
    }

    if (status != LXB_STATUS_OK || buf.failed) {
        free(buf.data);
        return NULL;
    }

    if (len != NULL) {
        *len = buf.len;
    }

    return buf.data;
}

char *
pf_node_inner_html(const PfNode *node, size_t *len)
{
    return pf_serialize(node, 0, len);
}

char *
pf_node_outer_html(const PfNode *node, size_t *len)
{
    return pf_serialize(node, 1, len);
}

/* ------------------------------------------------------------------------
 * Lookup
 * --------------------------------------------------------------------- */

PfNode *
pf_dom_get_element_by_id(PfDoc *doc, const char *id)
{
    lxb_dom_node_t *root, *n;
    size_t id_len, len;
    const lxb_char_t *value;

    if (doc == NULL || id == NULL || id[0] == '\0') {
        return NULL;
    }

    id_len = strlen(id);
    root = &doc->html->dom_document.node;

    for (n = pf_walk_next(root, root); n != NULL; n = pf_walk_next(root, n)) {
        if (n->type != LXB_DOM_NODE_TYPE_ELEMENT) {
            continue;
        }

        /* lexbor keeps a direct pointer to the id attribute on each
         * element, so this is one pointer test per element. */
        value = lxb_dom_element_id(PF_EL(n), &len);

        if (value != NULL && len == id_len && memcmp(value, id, len) == 0) {
            return PF_OUT(n);
        }
    }

    return NULL;
}

static PfNodeList *
pf_nodelist_new(void)
{
    return (PfNodeList *) calloc(1, sizeof(PfNodeList));
}

/* The capacity is not stored: it is always the next power of two >= count,
 * minimum 16, so it can be recomputed. */
static int
pf_nodelist_add(PfNodeList *list, PfNode *node)
{
    size_t n = list->count;

    if (n == 0 || (n >= 16 && (n & (n - 1)) == 0)) {
        size_t ncap = (n == 0) ? 16 : n * 2;
        PfNode **items;

        if (ncap > (size_t) -1 / sizeof(PfNode *)) {
            return 0;
        }

        items = (PfNode **) realloc(list->items, ncap * sizeof(PfNode *));
        if (items == NULL) {
            return 0;
        }

        list->items = items;
    }

    list->items[list->count++] = node;

    return 1;
}

void
pf_nodelist_free(PfNodeList *list)
{
    if (list != NULL) {
        free(list->items);
        free(list);
    }
}

PfNodeList *
pf_node_get_elements_by_tag(PfNode *root, const char *tag)
{
    lxb_dom_node_t *r = PF_N(root);
    lxb_dom_node_t *n;
    PfNodeList *list;
    size_t tag_len, name_len;
    const lxb_char_t *name;
    int all;

    if (r == NULL || tag == NULL) {
        return NULL;
    }

    list = pf_nodelist_new();
    if (list == NULL) {
        return NULL;
    }

    tag_len = strlen(tag);
    all = (tag_len == 1 && tag[0] == '*');

    for (n = pf_walk_next(r, r); n != NULL; n = pf_walk_next(r, n)) {
        if (n->type != LXB_DOM_NODE_TYPE_ELEMENT) {
            continue;
        }

        if (!all) {
            name = lxb_dom_element_local_name(PF_EL(n), &name_len);

            if (name == NULL || !pf_ieq(name, name_len, tag)) {
                continue;
            }
        }

        if (!pf_nodelist_add(list, PF_OUT(n))) {
            pf_nodelist_free(list);
            return NULL;
        }
    }

    return list;
}

/* ---- CSS selectors ---- */

static PfDomStatus
pf_selectors_ready(PfDoc *doc)
{
    /*
     * The parser is given a memory pool that we own. Left to itself lexbor
     * makes a new pool for every selector and keeps pointing at it after the
     * selector is freed, so a parser could not be used twice.
     */
    if (doc->css_mem == NULL) {
        doc->css_mem = lxb_css_memory_create();
        if (doc->css_mem == NULL) {
            return PF_DOM_ERR_MEMORY;
        }

        if (lxb_css_memory_init(doc->css_mem, 128) != LXB_STATUS_OK) {
            (void) lxb_css_memory_destroy(doc->css_mem, true);
            doc->css_mem = NULL;
            return PF_DOM_ERR_MEMORY;
        }
    }

    if (doc->css == NULL) {
        doc->css = lxb_css_parser_create();
        if (doc->css == NULL) {
            return PF_DOM_ERR_MEMORY;
        }

        if (lxb_css_parser_init(doc->css, NULL) != LXB_STATUS_OK) {
            (void) lxb_css_parser_destroy(doc->css, true);
            doc->css = NULL;
            return PF_DOM_ERR_MEMORY;
        }

        lxb_css_parser_memory_set(doc->css, doc->css_mem);
    }

    if (doc->selectors == NULL) {
        doc->selectors = lxb_selectors_create();
        if (doc->selectors == NULL) {
            return PF_DOM_ERR_MEMORY;
        }

        if (lxb_selectors_init(doc->selectors) != LXB_STATUS_OK) {
            (void) lxb_selectors_destroy(doc->selectors, true);
            doc->selectors = NULL;
            return PF_DOM_ERR_MEMORY;
        }

        /* Report each matching node once, even when several selectors of a
         * comma list match it. */
        lxb_selectors_opt_set(doc->selectors, LXB_SELECTORS_OPT_MATCH_FIRST);
    }

    return PF_DOM_OK;
}

static PfDomStatus
pf_selector_parse(PfDoc *doc, const char *selector,
                  lxb_css_selector_list_t **out)
{
    lxb_css_selector_list_t *list;
    size_t len;
    PfDomStatus st;

    *out = NULL;

    if (doc == NULL || selector == NULL) {
        return PF_DOM_ERR_ARG;
    }

    st = pf_selectors_ready(doc);
    if (st != PF_DOM_OK) {
        return st;
    }

    len = strlen(selector);

    if (!pf_utf8_valid((const unsigned char *) selector, len)) {
        return PF_DOM_ERR_SYNTAX;
    }

    list = lxb_css_selectors_parse(doc->css, (const lxb_char_t *) selector,
                                   len);

    if (doc->css->status != LXB_STATUS_OK || list == NULL) {
        lxb_status_t status = doc->css->status;

        lxb_css_memory_clean(doc->css_mem);

        return (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION)
               ? PF_DOM_ERR_MEMORY : PF_DOM_ERR_SYNTAX;
    }

    *out = list;

    return PF_DOM_OK;
}

typedef struct {
    PfNodeList *list;    /* NULL: stop at the first match */
    PfNode     *first;
    int         failed;
} PfFindCtx;

static lxb_status_t
pf_find_cb(lxb_dom_node_t *node, lxb_css_selector_specificity_t spec,
           void *ctx)
{
    PfFindCtx *find = (PfFindCtx *) ctx;

    (void) spec;

    if (find->list == NULL) {
        find->first = PF_OUT(node);
        return LXB_STATUS_STOP;
    }

    if (!pf_nodelist_add(find->list, PF_OUT(node))) {
        find->failed = 1;
        return LXB_STATUS_STOP;
    }

    return LXB_STATUS_OK;
}

PfDomStatus
pf_node_query_selector(PfNode *root, const char *selector, PfNode **out)
{
    PfDoc *doc = pf_node_doc(root);
    lxb_css_selector_list_t *list;
    PfFindCtx find;
    PfDomStatus st;
    lxb_status_t status;

    if (out == NULL) {
        return PF_DOM_ERR_ARG;
    }

    *out = NULL;

    st = pf_selector_parse(doc, selector, &list);
    if (st != PF_DOM_OK) {
        return st;
    }

    memset(&find, 0, sizeof(find));

    status = lxb_selectors_find(doc->selectors, PF_N(root), list,
                                pf_find_cb, &find);

    lxb_css_memory_clean(doc->css_mem);

    if (status != LXB_STATUS_OK && status != LXB_STATUS_STOP) {
        return (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION)
               ? PF_DOM_ERR_MEMORY : PF_DOM_ERR_INTERNAL;
    }

    *out = find.first;

    return PF_DOM_OK;
}

PfDomStatus
pf_node_query_selector_all(PfNode *root, const char *selector,
                           PfNodeList **out)
{
    PfDoc *doc = pf_node_doc(root);
    lxb_css_selector_list_t *list;
    PfFindCtx find;
    PfDomStatus st;
    lxb_status_t status;

    if (out == NULL) {
        return PF_DOM_ERR_ARG;
    }

    *out = NULL;

    st = pf_selector_parse(doc, selector, &list);
    if (st != PF_DOM_OK) {
        return st;
    }

    memset(&find, 0, sizeof(find));

    find.list = pf_nodelist_new();
    if (find.list == NULL) {
        lxb_css_memory_clean(doc->css_mem);
        return PF_DOM_ERR_MEMORY;
    }

    status = lxb_selectors_find(doc->selectors, PF_N(root), list,
                                pf_find_cb, &find);

    lxb_css_memory_clean(doc->css_mem);

    if (find.failed) {
        pf_nodelist_free(find.list);
        return PF_DOM_ERR_MEMORY;
    }

    if (status != LXB_STATUS_OK && status != LXB_STATUS_STOP) {
        pf_nodelist_free(find.list);
        return (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION)
               ? PF_DOM_ERR_MEMORY : PF_DOM_ERR_INTERNAL;
    }

    *out = find.list;

    return PF_DOM_OK;
}

PfDomStatus
pf_node_matches(PfNode *el, const char *selector, int *out)
{
    PfDoc *doc = pf_node_doc(el);
    lxb_css_selector_list_t *list;
    PfFindCtx find;
    PfDomStatus st;
    lxb_status_t status;

    if (out == NULL) {
        return PF_DOM_ERR_ARG;
    }

    *out = 0;

    if (el != NULL && !pf_is_element(el)) {
        return PF_DOM_ERR_TYPE;
    }

    st = pf_selector_parse(doc, selector, &list);
    if (st != PF_DOM_OK) {
        return st;
    }

    memset(&find, 0, sizeof(find));

    status = lxb_selectors_match_node(doc->selectors, PF_N(el), list,
                                      pf_find_cb, &find);

    lxb_css_memory_clean(doc->css_mem);

    if (status != LXB_STATUS_OK && status != LXB_STATUS_STOP) {
        return (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION)
               ? PF_DOM_ERR_MEMORY : PF_DOM_ERR_INTERNAL;
    }

    *out = (find.first != NULL);

    return PF_DOM_OK;
}

/* ------------------------------------------------------------------------
 * Misc
 * --------------------------------------------------------------------- */

void
pf_free(void *p)
{
    free(p);
}

const char *
pf_dom_status_str(PfDomStatus st)
{
    switch (st) {
        case PF_DOM_OK:            return "ok";
        case PF_DOM_ERR_ARG:       return "bad argument";
        case PF_DOM_ERR_TYPE:      return "wrong node type";
        case PF_DOM_ERR_HIERARCHY: return "hierarchy request error";
        case PF_DOM_ERR_NOT_FOUND: return "not found";
        case PF_DOM_ERR_SYNTAX:    return "selector syntax error";
        case PF_DOM_ERR_MEMORY:    return "out of memory";
        case PF_DOM_ERR_INTERNAL:  return "internal error";
        case PF_DOM_ERR_WRONG_DOC: return "wrong document";
    }

    return "unknown";
}

const char *
pf_dom_engine(void)
{
    return "lexbor " LEXBOR_VERSION_STRING;
}
