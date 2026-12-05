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

typedef struct {
    char   *text;      /* UTF-8 (or the page's own bytes), NUL-terminated */
    size_t  text_len;
    PfLink *links;     /* in document order, non-overlapping */
    size_t  nlinks;
} PfPage;

/* Render HTML to readable text and record where each link is, so a GUI can
 * make the link text clickable.
 *   - strips <script>/<style>, converts block elements to newlines
 *   - decodes named AND numeric (&#NNN; / &#xHH;) entities to UTF-8
 *   - collapses runs of more than two newlines
 *   - a link with no visible text (e.g. an image link) is shown as "[link]"
 * Returns NULL on allocation failure. Free with pf_page_free(). */
PfPage *pf_render_page(const char *html, size_t html_len);
void    pf_page_free(PfPage *page);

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
