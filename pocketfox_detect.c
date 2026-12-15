/* SPDX-License-Identifier: MIT
 * pocketfox_detect — page era detection. See pocketfox_detect.h.
 *
 * A tag scanner, not a parser: it only counts evidence. Every signal is
 * capped, so one page full of <font> tags cannot outvote everything else.
 */
#include "pocketfox_detect.h"
#include <string.h>
#include <stdio.h>

#define SCAN_MAX (512u * 1024u)

/* evidence bits, for the reason text */
enum {
    F_FONT = 1, F_CENTER = 2, F_BODYATTR = 4, F_LAYOUTTABLE = 8, F_NESTED = 16,
    F_FRAMES = 32, F_OLDDOCTYPE = 64, F_RETROTAG = 128,
    M_DOCTYPE = 256, M_VIEWPORT = 512, M_SEMANTIC = 1024, M_CSS = 2048,
    M_CLASSES = 4096, M_SRCSET = 8192, M_FLEX = 16384
};

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

/* Case-insensitive: does s[0..n) start with the lowercase word w? */
static int starts(const char *s, size_t n, const char *w) {
    size_t i;
    for (i = 0; w[i]; i++)
        if (i >= n || lower((unsigned char)s[i]) != w[i]) return 0;
    return 1;
}

/* Case-insensitive search for lowercase needle in s[0..n). */
static const char *find(const char *s, size_t n, const char *needle) {
    size_t m = strlen(needle), i;
    if (m == 0 || m > n) return NULL;
    for (i = 0; i + m <= n; i++)
        if (starts(s + i, n - i, needle)) return s + i;
    return NULL;
}

/* Attribute name present in a tag's attribute text a[0..n)? (name then
 * optional spaces then '=', or a bare name; preceded by space or quote) */
static int has_attr(const char *a, size_t n, const char *name) {
    size_t m = strlen(name), i;
    for (i = 0; i + m <= n; i++) {
        if ((i == 0 || is_space((unsigned char)a[i - 1]) || a[i - 1] == '"' || a[i - 1] == '\'') &&
            starts(a + i, n - i, name)) {
            size_t j = i + m;
            if (j >= n) return 1;
            if (a[j] == '=' || is_space((unsigned char)a[j]) || a[j] == '>') return 1;
        }
    }
    return 0;
}

static int cap_add(int *score, int *count, int each, int maxcount) {
    if (*count >= maxcount) return 0;
    (*count)++;
    *score += each;
    return 1;
}

const char *pf_detect_style_name(int style) {
    switch (style) {
    case PF_STYLE_MODERN: return "Modern layout";
    case PF_STYLE_SCRIPT: return "Needs JavaScript";
    default: return "Classic layout";
    }
}

static void add_reason(char *r, size_t rsz, const char *what) {
    size_t l = strlen(r);
    if (l + strlen(what) + 3 >= rsz) return;
    if (l) { r[l++] = ','; r[l++] = ' '; r[l] = '\0'; }
    strcat(r, what);
}

void pf_detect_page(const char *html, size_t len, PfDetect *out) {
    size_t i = 0, n = len > SCAN_MAX ? SCAN_MAX : len;
    int classic = 0, modern = 0, feats = 0, in_body = 0, table_depth = 0, max_depth = 0;
    int c_font = 0, c_center = 0, c_table = 0, c_img = 0, c_cell = 0, c_retro = 0;
    int c_sem = 0, c_css = 0, classes = 0, data_attrs = 0;
    int saw_doctype = 0, body_attr_done = 0, srcset_done = 0, flex_done = 0, svg_done = 0;
    long text = 0, script_bytes = 0;
    int scripts = 0, content = 0;   /* pictures, links, controls in <body> */

    memset(out, 0, sizeof(*out));
    if (!html) { n = 0; }

    while (i < n) {
        const char *tag, *attrs;
        size_t tl, al, j;
        int closing = 0;
        if (html[i] != '<') {
            if (in_body && !is_space((unsigned char)html[i])) text++;
            i++;
            continue;
        }
        /* comment */
        if (starts(html + i, n - i, "<!--")) {
            const char *e = find(html + i + 4, n - i - 4, "-->");
            i = e ? (size_t)(e - html) + 3 : n;
            continue;
        }
        /* doctype */
        if (starts(html + i, n - i, "<!doctype")) {
            const char *e = memchr(html + i, '>', n - i);
            size_t dl = e ? (size_t)(e - (html + i)) : n - i;
            saw_doctype = 1;
            if (find(html + i, dl, "html 3.2") || find(html + i, dl, "html 2.0")) {
                classic += 4; feats |= F_OLDDOCTYPE;
            } else if (find(html + i, dl, "transitional") || find(html + i, dl, "frameset")) {
                classic += 2; feats |= F_OLDDOCTYPE;
            } else if (!find(html + i, dl, "public") && !find(html + i, dl, "system")) {
                modern += 3; feats |= M_DOCTYPE;      /* <!DOCTYPE html> */
            }
            i += dl + 1;
            continue;
        }
        j = i + 1;
        if (j < n && html[j] == '/') { closing = 1; j++; }
        if (j >= n || !((html[j] >= 'a' && html[j] <= 'z') || (html[j] >= 'A' && html[j] <= 'Z'))) {
            if (in_body) text++;    /* a lone '<' is text */
            i++;
            continue;
        }
        tag = html + j;
        while (j < n && !is_space((unsigned char)html[j]) && html[j] != '>' && html[j] != '/') j++;
        tl = (size_t)(html + j - tag);
        attrs = html + j;
        {   /* to the closing '>', skipping quoted values */
            char q = 0;
            while (j < n) {
                char ch = html[j];
                if (q) { if (ch == q) q = 0; }
                else if (ch == '"' || ch == '\'') q = ch;
                else if (ch == '>') break;
                j++;
            }
        }
        al = (size_t)(html + j - attrs);
        i = j < n ? j + 1 : n;

#define TAG(w) (tl == sizeof(w) - 1 && starts(tag, tl, w))
        if (closing) {
            if (TAG("table") && table_depth > 0) table_depth--;
            continue;
        }
        /* counts that apply to any tag */
        {
            const char *p = attrs;
            size_t left = al;
            const char *hit;
            while ((hit = find(p, left, "class=")) != NULL) {
                classes++;
                left -= (size_t)(hit - p) + 6;
                p = hit + 6;
            }
            p = attrs; left = al;
            while ((hit = find(p, left, " data-")) != NULL) {
                data_attrs++;
                left -= (size_t)(hit - p) + 6;
                p = hit + 6;
            }
            if (!srcset_done && (has_attr(attrs, al, "srcset") || TAG("picture"))) {
                srcset_done = 1; modern += 2; feats |= M_SRCSET;
            }
            if (has_attr(attrs, al, "bgcolor") && !TAG("body") && !TAG("table"))
                if (cap_add(&classic, &c_cell, 1, 4)) feats |= F_LAYOUTTABLE;
        }
        if (TAG("script") || TAG("style")) {
            /* skip to the matching close tag; measure scripts, peek in styles */
            int is_script = TAG("script");
            const char *e = find(html + i, n - i, is_script ? "</script" : "</style");
            size_t body_len = e ? (size_t)(e - (html + i)) : n - i;
            if (is_script) {
                scripts++;
                script_bytes += (long)body_len;
            } else if (!flex_done && (find(html + i, body_len, "display:flex") ||
                                      find(html + i, body_len, "display: flex") ||
                                      find(html + i, body_len, "display:grid") ||
                                      find(html + i, body_len, "display: grid"))) {
                flex_done = 1; modern += 2; feats |= M_FLEX;
            }
            i += body_len;
            continue;
        }
        if (TAG("noscript")) {   /* fallback text does not count as the page's text */
            const char *e = find(html + i, n - i, "</noscript");
            i = e ? (size_t)(e - html) : n;
            continue;
        }
        if (in_body && ((TAG("img") && has_attr(attrs, al, "src")) ||
                        (TAG("a") && has_attr(attrs, al, "href")) || TAG("input") ||
                        TAG("button") || TAG("video") || TAG("textarea")))
            content++;
        if (TAG("body")) {
            in_body = 1;
            if (!body_attr_done &&
                (has_attr(attrs, al, "bgcolor") || has_attr(attrs, al, "background") ||
                 has_attr(attrs, al, "text") || has_attr(attrs, al, "link") ||
                 has_attr(attrs, al, "vlink") || has_attr(attrs, al, "alink"))) {
                body_attr_done = 1; classic += 4; feats |= F_BODYATTR;
            }
        } else if (TAG("font") || TAG("basefont")) {
            if (cap_add(&classic, &c_font, 2, 4)) feats |= F_FONT;
        } else if (TAG("center")) {
            if (cap_add(&classic, &c_center, 3, 2)) feats |= F_CENTER;
        } else if (TAG("table")) {
            table_depth++;
            if (table_depth > max_depth) max_depth = table_depth;
            if (has_attr(attrs, al, "width") || has_attr(attrs, al, "bgcolor") ||
                has_attr(attrs, al, "cellpadding") || has_attr(attrs, al, "cellspacing") ||
                has_attr(attrs, al, "border") || has_attr(attrs, al, "background"))
                if (cap_add(&classic, &c_table, 2, 4)) feats |= F_LAYOUTTABLE;
        } else if (TAG("img")) {
            if (has_attr(attrs, al, "border") || has_attr(attrs, al, "hspace") ||
                has_attr(attrs, al, "vspace") || has_attr(attrs, al, "align"))
                cap_add(&classic, &c_img, 1, 3);
        } else if (TAG("frameset")) {
            if (!(feats & F_FRAMES)) { classic += 5; feats |= F_FRAMES; }
        } else if (TAG("marquee") || TAG("blink") || TAG("spacer") || TAG("bgsound")) {
            if (cap_add(&classic, &c_retro, 3, 2)) feats |= F_RETROTAG;
        } else if (TAG("meta")) {
            if (find(attrs, al, "viewport")) {
                if (!(feats & M_VIEWPORT)) { modern += 4; feats |= M_VIEWPORT; }
            }
        } else if (TAG("header") || TAG("nav") || TAG("main") || TAG("article") ||
                   TAG("section") || TAG("footer") || TAG("aside") || TAG("figure")) {
            if (cap_add(&modern, &c_sem, 1, 6)) feats |= M_SEMANTIC;
        } else if (TAG("link")) {
            if (find(attrs, al, "stylesheet"))
                if (cap_add(&modern, &c_css, 1, 3)) feats |= M_CSS;
        } else if (TAG("svg")) {
            if (!svg_done) { svg_done = 1; modern += 1; }
        }
#undef TAG
    }

    if (max_depth >= 2 && c_table > 0) { classic += 3; feats |= F_NESTED; }
    if (!saw_doctype) classic += 1;
    if (classes >= 30) { modern += 2; feats |= M_CLASSES; }
    if (classes >= 150) modern += 2;
    if (data_attrs >= 20) modern += 1;

    out->classic = classic;
    out->modern = modern;
    out->body_text = text;
    out->script_bytes = script_bytes;
    out->scripts = scripts;

    /* Built by script: hardly any text, pictures or links of its own, and
     * real code to run. (A 1990s page of image links has little text but
     * plenty of content.) */
    if (text < 200 && content < 5 && scripts > 0 && (script_bytes > 2000 || scripts >= 3) &&
        !(feats & F_FRAMES)) {
        out->style = PF_STYLE_SCRIPT;
        sprintf(out->reason, "%ld bytes of text, %d scripts", text, scripts);   /* < 60 chars */
        return;
    }
    out->style = modern > classic ? PF_STYLE_MODERN : PF_STYLE_CLASSIC;
    if (out->style == PF_STYLE_CLASSIC) {
        if (feats & F_LAYOUTTABLE) add_reason(out->reason, sizeof(out->reason), "layout tables");
        if (feats & F_FONT) add_reason(out->reason, sizeof(out->reason), "<font>");
        if (feats & F_CENTER) add_reason(out->reason, sizeof(out->reason), "<center>");
        if (feats & F_BODYATTR) add_reason(out->reason, sizeof(out->reason), "page colors");
        if (feats & F_FRAMES) add_reason(out->reason, sizeof(out->reason), "frames");
        if (feats & F_OLDDOCTYPE) add_reason(out->reason, sizeof(out->reason), "old doctype");
        if (feats & F_RETROTAG) add_reason(out->reason, sizeof(out->reason), "<marquee>/<blink>");
        if (!out->reason[0]) add_reason(out->reason, sizeof(out->reason), "plain HTML");
    } else {
        if (feats & M_DOCTYPE) add_reason(out->reason, sizeof(out->reason), "HTML5");
        if (feats & M_VIEWPORT) add_reason(out->reason, sizeof(out->reason), "viewport");
        if (feats & M_SEMANTIC) add_reason(out->reason, sizeof(out->reason), "semantic tags");
        if (feats & M_CSS) add_reason(out->reason, sizeof(out->reason), "stylesheets");
        if (feats & M_CLASSES) add_reason(out->reason, sizeof(out->reason), "CSS classes");
        if (feats & M_SRCSET) add_reason(out->reason, sizeof(out->reason), "srcset");
        if (feats & M_FLEX) add_reason(out->reason, sizeof(out->reason), "flex/grid");
    }
}
