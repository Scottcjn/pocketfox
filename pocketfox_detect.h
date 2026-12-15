/* SPDX-License-Identifier: MIT
 * pocketfox_detect — which era a page was written in, from its raw HTML,
 * so PocketFox can draw it the way it was meant to be seen:
 *   PF_STYLE_CLASSIC  1990s/2000s HTML: layout tables, <font>, <center>,
 *                     <body bgcolor>... -> classic layout (tables, pictures, colors)
 *   PF_STYLE_MODERN   HTML5 + CSS: viewport meta, <header>/<nav>/<section>,
 *                     class-heavy markup, srcset -> modern flow layout
 *   PF_STYLE_SCRIPT   built by JavaScript: an almost empty <body> plus
 *                     scripts -> say so, show <noscript>
 * A cheap single pass over at most the first 512 KB; no allocation.
 * Pure C89, testable anywhere.
 */
#ifndef POCKETFOX_DETECT_H
#define POCKETFOX_DETECT_H

#include <stddef.h>

#define PF_STYLE_CLASSIC 0
#define PF_STYLE_MODERN  1
#define PF_STYLE_SCRIPT  2

typedef struct {
    int style;          /* PF_STYLE_* */
    int classic;        /* evidence scores, for the status bar and tests */
    int modern;
    long body_text;     /* visible-text bytes seen in <body> (outside script/style) */
    long script_bytes;  /* inline <script> bytes */
    int  scripts;       /* <script> elements (inline or src) */
    char reason[96];    /* short human reason, e.g. "layout tables, <font>, bgcolor" */
} PfDetect;

/* Classify html[0..len). Never fails; an empty page is CLASSIC. */
void pf_detect_page(const char *html, size_t len, PfDetect *out);

/* "Classic layout", "Modern layout", "Needs JavaScript" */
const char *pf_detect_style_name(int style);

#endif
