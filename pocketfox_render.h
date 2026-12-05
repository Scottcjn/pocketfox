/* SPDX-License-Identifier: MIT
 * pocketfox_render — HTML-to-text rendering for PocketFox.
 *
 * Extracted from the GUI into a standalone, unit-testable C module (the
 * renderer should not live buried in the Cocoa layer). Pure C89/C99, no
 * dependencies — builds and tests on any host, ships to PowerPC Tiger.
 */
#ifndef POCKETFOX_RENDER_H
#define POCKETFOX_RENDER_H

#include <stddef.h>

/* A link in rendered text: bytes [start, end) of PfPage.text are the link's
 * visible text, and href is its target exactly as written in the page (with
 * HTML entities such as &amp; decoded). Resolve it against the page URL with
 * pf_resolve_url() before fetching. */
typedef struct {
    size_t start;
    size_t end;
    char  *href;
} PfLink;

/* Text styling: bytes [start, end) of PfPage.text. Spans may nest and are
 * not in document order. */
#define PF_BOLD    1u
#define PF_ITALIC  2u
#define PF_MONO    4u
#define PF_HEADING(level)      ((unsigned)(level) << 8)   /* 1..6 */
#define PF_HEADING_LEVEL(st)   (((st) >> 8) & 7u)        /* 0 = not a heading */

typedef struct {
    size_t   start;
    size_t   end;
    unsigned style;    /* PF_BOLD | PF_ITALIC | PF_MONO | PF_HEADING(n) */
} PfSpan;

/* A GET form with one text field (a search box). The page text shows it
 * as a link whose href is PF_HREF_FORM followed by its index in forms. */
typedef struct {
    char *action;      /* as written in the page ("" = the page's own URL) */
    char *field;       /* name of the text field the user fills in */
    char *hidden;      /* the other fields, URL-encoded: "a=1&b=2" (or "") */
} PfForm;

#define PF_HREF_FORM   "pocketfox-form:"    /* + decimal index into PfPage.forms */
#define PF_HREF_IMAGE  "pocketfox-image:"   /* + image URL as written in the page */

typedef struct {
    char   *text;      /* UTF-8 (or the page's own bytes), NUL-terminated */
    size_t  text_len;
    PfLink *links;     /* in document order, non-overlapping */
    size_t  nlinks;
    PfSpan *spans;
    size_t  nspans;
    int     reader;    /* 1 if reader mode found a main/article and used it */
    PfForm *forms;
    size_t  nforms;
} PfPage;

/* Render options */
#define PF_OPT_READER  1u   /* show only <main> / <article> / role="main" if the
                               page has one, and drop nav/aside/footer */

/* Render HTML to readable text and record where links and styled runs are.
 *   - an element stack: <script>, <style>, <head>, <svg>, <select>, <button>,
 *     <video>..., and anything with hidden / aria-hidden="true" /
 *     display:none, produce no text
 *   - whitespace collapses as in a browser (except inside <pre>)
 *   - block elements become line breaks, paragraphs blank lines; list items
 *     are bulleted (or numbered in <ol>); table cells are spaced, rows broken
 *   - decodes named AND numeric (&#NNN; / &#xHH;) entities to UTF-8
 *   - a link with no visible text (e.g. an image link) shows its image's
 *     alt text, else "[link]"
 *   - page mode only: a standalone image becomes a "[image: alt]" link to
 *     PF_HREF_IMAGE + its URL (srcset: the smallest variant >= 400 px wide;
 *     icons, tracking pixels and SVG are left out), and a GET form with a
 *     text field becomes a "[label ...]" link to PF_HREF_FORM + index
 * Returns NULL on allocation failure. Free with pf_page_free(). */
PfPage *pf_render_page_opts(const char *html, size_t html_len, unsigned opts);
PfPage *pf_render_page(const char *html, size_t html_len);   /* opts = 0 */
void    pf_page_free(PfPage *page);

/* The URL that submitting form f with text gives: action_abs (the form's
 * action already resolved to an absolute URL) with its query replaced by
 * the hidden fields and field=text, URL-encoded. Returns 0, or -1 if it
 * does not fit in outsz. */
int pf_form_url(const char *action_abs, const PfForm *f, const char *text,
                char *out, size_t outsz);

/* application/x-www-form-urlencoded: space -> '+', A-Z a-z 0-9 * - . _
 * kept, every other byte %XX. Returns the length written, or (size_t)-1
 * if it does not fit (out is then an empty string). */
size_t pf_urlencode(const char *in, char *out, size_t outsz);

/* Convert n byte offsets into page->text (any order) into UTF-16 code-unit
 * offsets, what Cocoa's NSRange uses. One pass over the text after sorting.
 * Returns 0, or -1 on allocation failure. */
int pf_utf16_offsets(const PfPage *page, const size_t *byte_off,
                     unsigned long *u16_off, size_t n);

/* Convert the byte offsets of page->links into UTF-16 code-unit offsets (what
 * Cocoa's NSRange uses), assuming page->text is UTF-8. One pass over the text.
 * starts/lens must each hold page->nlinks entries. */
void pf_page_utf16_ranges(const PfPage *page, unsigned long *starts, unsigned long *lens);

/* Render HTML to readable plain text with links shown inline as "text <URL>".
 * Returns a malloc'd NUL-terminated string the caller must free(); NULL on
 * allocation failure. Output is bounds-checked (never overruns its buffer). */
char *pf_strip_html(const char *html, size_t html_len);

/* Extract the document <title> into title_buf (NUL-terminated, truncated to
 * bufsz). Sets an empty string if no title. */
void pf_extract_title(const char *html, size_t len, char *title_buf, size_t bufsz);

#endif /* POCKETFOX_RENDER_H */
