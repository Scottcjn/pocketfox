/* SPDX-License-Identifier: MIT
 * Unit tests for pocketfox_render — runs on any host (no Cocoa/Tiger needed).
 *   cc -I.. -o /tmp/test_render test_render.c ../pocketfox_render.c && /tmp/test_render
 */
#include "../pocketfox_render.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails = 0;

static void expect_contains(const char *html, const char *needle, const char *label) {
    char *out = pf_strip_html(html, strlen(html));
    int ok = out && strstr(out, needle) != NULL;
    printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", label);
    if (!ok) { fails++; printf("        got: %s\n", out ? out : "(null)"); }
    free(out);
}

static void expect_absent(const char *html, const char *needle, const char *label) {
    char *out = pf_strip_html(html, strlen(html));
    int ok = out && strstr(out, needle) == NULL;
    printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", label);
    if (!ok) { fails++; printf("        got: %s\n", out ? out : "(null)"); }
    free(out);
}

/* Page mode: the text of link k must be `text` and its href `href`. */
static void expect_link(const char *html, size_t k, const char *text, const char *href,
                        const char *label) {
    PfPage *pg = pf_render_page(html, strlen(html));
    int ok = pg && k < pg->nlinks &&
             pg->links[k].end - pg->links[k].start == strlen(text) &&
             strncmp(pg->text + pg->links[k].start, text, strlen(text)) == 0 &&
             strcmp(pg->links[k].href, href) == 0;
    printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", label);
    if (!ok) {
        fails++;
        if (!pg) printf("        (null page)\n");
        else if (k >= pg->nlinks) printf("        only %lu links; text: %s\n",
                                         (unsigned long)pg->nlinks, pg->text);
        else printf("        got [%.*s] -> %s\n",
                    (int)(pg->links[k].end - pg->links[k].start),
                    pg->text + pg->links[k].start, pg->links[k].href);
    }
    pf_page_free(pg);
}

static void expect_nlinks(const char *html, size_t n, const char *label) {
    PfPage *pg = pf_render_page(html, strlen(html));
    int ok = pg && pg->nlinks == n;
    printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", label);
    if (!ok) { fails++; printf("        got %ld links\n", pg ? (long)pg->nlinks : -1L); }
    pf_page_free(pg);
}

int main(void) {
    char title[128];

    /* 1. THE bug we fixed: numeric entities used to render '?' */
    expect_contains("<p>caf&#233;</p>", "caf\xc3\xa9", "decimal entity &#233; -> UTF-8 e-acute");
    expect_contains("<p>&#8364;5</p>", "\xe2\x82\xac", "decimal entity &#8364; -> UTF-8 euro");
    expect_contains("<p>&#x2764;</p>", "\xe2\x9d\xa4", "hex entity &#x2764; -> UTF-8 heart");
    expect_absent("<p>caf&#233;</p>", "?", "no '?' placeholder left for numeric entities");

    /* 2. links are now visible (were stripped/invisible) */
    expect_contains("<a href=\"https://rustchain.org\">RustChain</a>",
                    "RustChain <https://rustchain.org>", "anchor surfaces its href");
    expect_contains("<a href='/page'>x</a>", "<", "single-quoted href captured");

    /* 3. named entities still work */
    expect_contains("a &amp; b", "a & b", "named &amp;");
    expect_contains("&copy;2026", "(c)2026", "named &copy; -> (c)");

    /* 4. script/style stripped, blocks -> newlines */
    expect_absent("<script>var x=1;</script>hi", "var x", "script body stripped");
    expect_contains("<li>one</li>", "- one", "li -> bullet");
    expect_contains("x<br>y", "x\ny", "<br> mid-buffer -> newline");
    expect_contains("x<br>", "x\n", "trailing <br> at buffer end -> newline (off-by-one)");

    /* 5. bounds safety: a li/h-heavy page must not crash (latent overflow fix) */
    {
        char big[4096]; int p = 0, n;
        for (n = 0; n < 200; n++) p += sprintf(big + p, "<li>x</li>");
        char *out = pf_strip_html(big, strlen(big));
        printf(out ? "  PASS: 200x <li> no crash/overflow\n" : "  FAIL: overflow\n");
        if (!out) fails++;
        free(out);
    }

    /* 6. title extraction */
    pf_extract_title("<html><head><title>Hello</title></head>", 40, title, sizeof(title));
    printf(strcmp(title, "Hello") == 0 ? "  PASS: title extracted\n" : "  FAIL: title (%s)\n", title);
    if (strcmp(title, "Hello") != 0) fails++;


    expect_absent("<head><link rel=icon href=x></head><title>T</title>", " - ",
                  "<link> in <head> is not a list item");
    expect_contains("<ul><li class=a>one<li>two</ul>", " - one", "<li> with attributes still a bullet");

    /* 3. page mode: clickable link spans */
    expect_link("<p>Go to <a href=\"/a\">first</a> or <a href=\"/b\">second</a>.</p>",
                1, "second", "/b", "second of two links: right text and href");
    expect_link("<a href=\"?q=1&amp;page=2\">next</a>", 0, "next", "?q=1&page=2",
                "&amp; in href decoded to &");
    expect_link("<a class=x href = 'p.html' >P</a>", 0, "P", "p.html",
                "spaces around = and single quotes");
    expect_link("<a data-href=\"/no\" href=\"/yes\">Y</a>", 0, "Y", "/yes",
                "data-href is not href");
    expect_link("<a href=\"/img\"><img src=x.png></a>", 0, "[link]", "/img",
                "image-only link shown as [link]");
    expect_link("<p>caf&#233; <a href=\"/c\">caf&#233;</a></p>", 0, "caf\xc3\xa9", "/c",
                "link text with an entity");
    expect_link("<a href=\"/x\">one<a href=\"/y\">two</a>", 0, "one", "/x",
                "unclosed <a> ends where the next starts");
    expect_link("<p>a</p>\n\n\n\n\n<p>b <a href=\"/z\">z</a></p>", 0, "z", "/z",
                "offsets survive blank-line collapsing");
    expect_nlinks("<a name=\"top\">anchor</a>", 0, "<a name> without href is not a link");
    expect_nlinks("</a></a><p>stray closers</p>", 0, "stray </a> is harmless");
    expect_nlinks("<script>var s='<a href=\"/js\">x</a>';</script>", 0, "no links inside <script>");
    {
        /* UTF-16 ranges: "é" is 2 UTF-8 bytes but 1 UTF-16 unit; U+1F600 is
         * 4 bytes but 2 units (a surrogate pair). */
        const char *h = "\xc3\xa9 <a href=\"/1\">x</a> \xf0\x9f\x98\x80 <a href=\"/2\">yy</a>";
        PfPage *pg = pf_render_page(h, strlen(h));
        unsigned long st[2], ln[2];
        int ok;
        pf_page_utf16_ranges(pg, st, ln);
        ok = pg->nlinks == 2 && st[0] == 2 && ln[0] == 1 && st[1] == 7 && ln[1] == 2;
        printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", "UTF-16 ranges for Cocoa (accent + emoji)");
        if (!ok) { fails++; printf("        got %lu+%lu, %lu+%lu\n", st[0], ln[0], st[1], ln[1]); }
        pf_page_free(pg);
    }
    {
        /* Input not NUL-terminated: renderer must stay inside html_len. */
        char buf[8];
        PfPage *pg;
        memcpy(buf, "<a href", 7);
        buf[7] = '&';
        pg = pf_render_page(buf, sizeof(buf));
        printf(pg ? "  PASS: %s\n" : "  FAIL: %s\n", "unterminated input stays in bounds");
        if (!pg) fails++;
        pf_page_free(pg);
    }
    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
