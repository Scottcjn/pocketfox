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

typedef struct {
    char   *text;      /* UTF-8 (or the page's own bytes), NUL-terminated */
    size_t  text_len;
    PfLink *links;     /* in document order, non-overlapping */
    size_t  nlinks;
    PfSpan *spans;
    size_t  nspans;
    int     reader;    /* 1 if reader mode found a main/article and used it */
} PfPage;

/* Render options */
#define PF_OPT_READER  1u   /* show only <main> / <article> / role="main" if the
                               page has one, and drop nav/aside/footer/forms */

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
 * Returns NULL on allocation failure. Free with pf_page_free(). */
PfPage *pf_render_page_opts(const char *html, size_t html_len, unsigned opts);
PfPage *pf_render_page(const char *html, size_t html_len);   /* opts = 0 */
void    pf_page_free(PfPage *page);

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
