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

/* One control of a form, in document order. */
#define PF_FIELD_TEXT      0   /* also any other text-like <input> type: date, color... */
#define PF_FIELD_PASSWORD  1
#define PF_FIELD_EMAIL     2
#define PF_FIELD_SEARCH    3
#define PF_FIELD_NUMBER    4
#define PF_FIELD_URL       5
#define PF_FIELD_TEL       6
#define PF_FIELD_TEXTAREA  7
#define PF_FIELD_CHECKBOX  8
#define PF_FIELD_RADIO     9
#define PF_FIELD_SELECT   10
#define PF_FIELD_HIDDEN   11
#define PF_FIELD_SUBMIT   12   /* <input type=submit|image>, <button type=submit> */

typedef struct {
    char   *name;          /* "" only for a nameless SUBMIT (a label, never sent) */
    int     type;          /* PF_FIELD_* */
    char   *value;         /* initial value; textarea: its text; checkbox/radio:
                              the value attribute, default "on"; select: the
                              value of the initially chosen option (or "") */
    char   *label;         /* <label for=id>, enclosing <label>, placeholder,
                              aria-label, else the name. SUBMIT: its text/value,
                              else "Submit" */
    int     checked;       /* checkbox/radio: 1 if checked. select: index of the
                              selected option (default 0) */
    char  **options;       /* select only: the options' text */
    char  **option_values; /* select only: their values (default: the text) */
    size_t  noptions;
    int     required;
    int     image;         /* SUBMIT from <input type=image>: sends name.x/name.y */
    int     key;           /* its data-pocketfox-key attribute (a decimal number), or -1;
                              a browser running scripts sets it to find the element */
} PfField;

#define PF_FORM_GET   0
#define PF_FORM_POST  1

/* Caps: further forms / fields / options are dropped silently. */
#define PF_MAX_FORMS    64
#define PF_MAX_FIELDS  256    /* per form */
#define PF_MAX_OPTIONS 512    /* per select */

/* A form. The page text shows it as a link whose href is PF_HREF_FORM
 * followed by its index in forms:
 *   - simple (a GET form with exactly one text field of type text, search,
 *     url, email or tel, plus only hidden fields and submit buttons): the
 *     link reads "[placeholder ...]" at that text field, and action/field/
 *     hidden with pf_form_url() are all the GUI needs;
 *   - any other form with a visible control: "[Form: title]" at its first
 *     visible control; submit it with pf_form_encode() (+ pf_form_get_url()
 *     for GET, or as an application/x-www-form-urlencoded POST body);
 *   - unsupported: "[Form: title (can't be sent)]" as plain text, no link;
 *   - a form with only hidden fields shows nothing.
 * Inputs outside the <form> that join it with form="id" are NOT collected. */
typedef struct {
    char *action;      /* as written in the page ("" = the page's own URL) */
    char *field;       /* name of the (first) search-type text field, or "" */
    char *hidden;      /* hidden fields and checked boxes, URL-encoded: "a=1&b=2" (or "") */
    int      method;      /* PF_FORM_GET or PF_FORM_POST */
    int      simple;      /* 1: one-text-field GET search form (see above) */
    int      unsupported; /* 1: has <input type=file>, enctype multipart/form-data
                             or text/plain, or method=dialog: cannot be sent */
    char    *title;       /* <legend>, else aria-label, else the submit button's
                             text/value, else "Form" */
    PfField *fields;      /* document order; disabled controls left out */
    size_t   nfields;
    int      key;         /* the <form>'s data-pocketfox-key, or -1 (see PfField.key) */
} PfForm;

#define PF_KEY_ATTR "data-pocketfox-key"

#define PF_HREF_FORM   "pocketfox-form:"    /* + decimal index into PfPage.forms */
#define PF_HREF_IMAGE  "pocketfox-image:"   /* + image URL as written in the page */

/* ---- classic page layout (PF_OPT_LAYOUT only; all empty otherwise) -------
 * Structure for drawing a 1990s page the way Netscape 3 did: NSTextTable
 * cells, inline images, colors, alignment. Byte offsets are into PfPage.text. */

#define PF_NO_COLOR (-1L)

/* <body> attributes. The first value of each attribute wins if a page has
 * several <body> tags. Colors are 0xRRGGBB or PF_NO_COLOR. */
typedef struct {
    long  bgcolor, text, link, vlink;
    char *background;          /* <body background=...> as written (entities decoded), or NULL */
} PfBody;

#define PF_ALIGN_LEFT    0
#define PF_ALIGN_CENTER  1
#define PF_ALIGN_RIGHT   2
#define PF_VALIGN_MIDDLE 0     /* the HTML default for cells */
#define PF_VALIGN_TOP    1
#define PF_VALIGN_BOTTOM 2

/* Inline image: exactly the 3 bytes EF BF BC (U+FFFC) at text[pos]. If the
 * image is inside <a>, the PfLink of that <a> covers those bytes. Sorted by pos. */
typedef struct {
    size_t pos;
    char  *src;                /* as written, entities decoded (never NULL or "") */
    char  *alt;                /* or "" */
    int    width, height;      /* attributes in px, 0 if absent or given as % */
    int    border;             /* -1 absent */
    int    align;              /* PF_ALIGN_RIGHT for align=right, else PF_ALIGN_LEFT */
} PfImage;

/* Paragraph alignment from <center>, <p align>, <div align>, <h1..6 align>:
 * bytes [start,end) are whole paragraphs. Ranges nest; the array is sorted
 * so that applying it in order makes the innermost win (an entry is never
 * inside a later one). Ranges never contain a table's text: a table inside
 * an aligned block gets PfTable.align, and its cells have their own align. */
typedef struct { size_t start, end; int align; } PfAlign;

/* <font color size>, <big>, <small>: size is HTML 1..7 (font size=+n/-n is
 * relative to 3; big/small are one step from the enclosing size), 0 =
 * unchanged; color PF_NO_COLOR = unchanged. Sorted like PfAlign (apply in
 * order, innermost wins). Like Netscape, fonts do not carry into tables:
 * ranges never contain a table's text. */
typedef struct { size_t start, end; long color; int size; } PfFont;

typedef struct {
    int  parent_cell;          /* index into PfPage.cells of the cell containing this table, -1 top level */
    int  nrows, ncols;         /* after rowspan/colspan placement */
    int  width, width_pct;     /* px if >0, else percent if >0 */
    int  border, cellpadding, cellspacing;   /* -1 absent */
    long bgcolor;
    int  align;                /* table align=, else inherited from an enclosing <center>/align block or cell */
} PfTable;

/* A table cell. Cells are sorted by start (document order; a nested table's
 * cells come after the cell containing them). The cells of one table are
 * contiguous text: cell k+1 of a table starts where cell k ends, the
 * table's text is exactly its cells, it starts at a paragraph start and the
 * text after it starts a new paragraph. A nested table lies inside its
 * parent cell's [start,end). */
typedef struct {
    int  table;                /* index into PfPage.tables */
    int  row, col, rowspan, colspan;   /* grid position (HTML table algorithm) */
    int  align, valign;        /* td align (default <tr align>, else LEFT; th CENTER), valign (default MIDDLE) */
    int  width, width_pct;
    long bgcolor;              /* td bgcolor, else its <tr bgcolor>, else PF_NO_COLOR */
    int  header;               /* th */
    size_t start, end;         /* one or more whole paragraphs; text[end-1] == '\n'; empty cell = "\n" */
} PfCell;

#define PF_MAX_IMAGES  300     /* further images are left out */
#define PF_MAX_TABLES  256     /* further tables are plain flow text */
#define PF_MAX_CELLS  8192     /* a table that would pass it becomes plain flow text */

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
    /* PF_OPT_LAYOUT only (zero/NULL, body colors PF_NO_COLOR, otherwise) */
    PfBody   body;
    PfImage *images;
    size_t   nimages;
    PfAlign *aligns;
    size_t   naligns;
    PfFont  *fonts;
    size_t   nfonts;
    PfTable *tables;
    size_t   ntables;
    PfCell  *cells;
    size_t   ncells;
} PfPage;

/* Render options */
#define PF_OPT_READER  1u   /* show only <main> / <article> / role="main" if the
                               page has one, and drop nav/aside/footer */
#define PF_OPT_LAYOUT  2u   /* classic layout: tables, inline images, colors,
                               alignment (see above). <br> runs are kept, cells
                               are not spaced with gaps, images are U+FFFC
                               placeholders instead of "[image]" links, text
                               directly inside <table>/<tr> goes before the
                               table. The text is always valid UTF-8: input
                               that is not valid UTF-8 is read as
                               Windows-1252 (whatever the page declares), and
                               PfImage src/alt, PfBody.background and form
                               strings are then UTF-8 too. Ignored together
                               with PF_OPT_READER (reader wins). */
#define PF_OPT_SCRIPTED 4u  /* the page's JavaScript ran: <noscript> content
                               is hidden, as a scripting browser hides it */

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
 *     text field becomes a "[label ...]" link to PF_HREF_FORM + index;
 *     other forms become "[Form: title]" links (see PfForm)
 * Returns NULL on allocation failure. Free with pf_page_free(). */
PfPage *pf_render_page_opts(const char *html, size_t html_len, unsigned opts);
PfPage *pf_render_page(const char *html, size_t html_len);   /* opts = 0 */
void    pf_page_free(PfPage *page);

/* The URL that submitting form f with text gives: action_abs (the form's
 * action already resolved to an absolute URL) with its query replaced by
 * the hidden fields and field=text, URL-encoded. Returns 0, or -1 if it
 * does not fit in outsz (out is then an empty string). */
int pf_form_url(const char *action_abs, const PfForm *f, const char *text,
                char *out, size_t outsz);

/* Encode form f as application/x-www-form-urlencoded "a=1&b=2", in document
 * order. values[i] (if values and values[i] are non-NULL) replaces
 * fields[i].value for text-like fields and textareas; checked[i] (if checked
 * is non-NULL) replaces fields[i].checked: the state of a checkbox/radio, the
 * chosen option index of a select. submit_index is the SUBMIT field used, or
 * -1. Sent: text-like fields and textareas always (even empty; textarea line
 * breaks as CRLF), hidden fields, checked checkboxes/radios, each select's
 * chosen option value, and only the chosen SUBMIT (an image button as
 * name.x=0&name.y=0). Nameless fields are never sent. Returns 0, or -1 if it
 * does not fit in outsz (out is then an empty string). */
int pf_form_encode(const PfForm *f, const char *const *values, const int *checked,
                   int submit_index, char *out, size_t outsz);

/* The GET URL for an encoded form: action_abs (absolute) with its query
 * replaced by encoded and its fragment dropped. Returns 0, or -1 if it does
 * not fit (out is then an empty string). */
int pf_form_get_url(const char *action_abs, const char *encoded, char *out, size_t outsz);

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
