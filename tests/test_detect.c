/* SPDX-License-Identifier: MIT
 * Tests for pocketfox_detect (page era detection).
 *   cc -std=c89 -I.. -o /tmp/test_detect test_detect.c ../pocketfox_detect.c && /tmp/test_detect
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pocketfox_detect.h"

static int fails = 0;

static void expect(const char *name, const char *html, int style) {
    PfDetect d;
    pf_detect_page(html, html ? strlen(html) : 0, &d);
    if (d.style == style) {
        printf("  PASS: %s (%s: %s)\n", name, pf_detect_style_name(d.style), d.reason);
    } else {
        printf("  FAIL: %s: got %s (classic %d, modern %d, text %ld, scripts %d), want %s\n",
               name, pf_detect_style_name(d.style), d.classic, d.modern, d.body_text,
               d.scripts, pf_detect_style_name(style));
        fails++;
    }
}

int main(void) {
    char *big;
    size_t i;
    PfDetect d;

    printf("pocketfox_detect tests\n");

    expect("empty", "", PF_STYLE_CLASSIC);
    expect("NULL", NULL, PF_STYLE_CLASSIC);
    expect("plain old page",
           "<html><head><title>Hi</title></head><body><h1>Hello</h1><p>Some words here.</p>"
           "<a href=\"x.html\">a link</a></body></html>", PF_STYLE_CLASSIC);

    expect("1996 layout table page",
           "<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 3.2 Final//EN\">"
           "<html><body bgcolor=\"#000000\" text=\"#ffffff\" link=\"#ff0000\">"
           "<center><table width=500 border=0 cellpadding=0><tr><td colspan=2>"
           "<font size=+2 color=yellow>Welcome!</font></td></tr>"
           "<tr><td><table bgcolor=navy width=100%><tr><td>nested</td></tr></table></td>"
           "<td><img src=a.gif border=0 width=10 height=10></td></tr></table></center>"
           "</body></html>", PF_STYLE_CLASSIC);

    /* the Space Jam pattern: a page of image links, little text, a few tiny scripts */
    {
        static char page[8192];
        strcpy(page, "<html><body bgcolor=\"#000000\" background=\"stars.gif\"><center>"
                     "<table width=500 border=0><tr>");
        for (i = 0; i < 12; i++)
            strcat(page, "<td align=center valign=top><a href=\"p.html\">"
                         "<img src=\"p.gif\" width=60 height=60 border=0 alt=\"Planet\"></a></td>");
        strcat(page, "</tr></table></center><script>var a=1;</script><script>b()</script>"
                     "<script src=\"x.js\"></script><script src=\"y.js\"></script></body></html>");
        expect("page of image links with tiny scripts", page, PF_STYLE_CLASSIC);
    }

    expect("frameset", "<html><frameset cols=\"20%,80%\"><frame src=a><frame src=b>"
                       "</frameset></html>", PF_STYLE_CLASSIC);

    expect("HTML5 article page",
           "<!doctype html><html lang=en><head><meta charset=utf-8>"
           "<meta name=\"viewport\" content=\"width=device-width\">"
           "<link rel=\"stylesheet\" href=\"s.css\"></head><body>"
           "<header class=\"site-header\"><nav class=\"nav\"><a class=\"nav-link\" href=/>Home</a>"
           "</nav></header><main class=\"content\"><article class=\"post\"><h1>Title</h1>"
           "<p class=\"lead\">Text text text.</p><picture><source srcset=\"a.webp\">"
           "<img src=a.jpg></picture></article></main><footer class=\"f\">c</footer>"
           "</body></html>", PF_STYLE_MODERN);

    expect("HTML5 with flex in <style>",
           "<!DOCTYPE html><html><head><style>.a{display: flex}</style></head><body>"
           "<section><p>hello there, this is a page</p></section></body></html>",
           PF_STYLE_MODERN);

    {
        static char page[16384];
        strcpy(page, "<!doctype html><html><head><meta name=viewport content=x></head>"
                     "<body><div id=\"root\"></div><noscript>You need to enable JavaScript "
                     "to run this app. Lots of words here that should not count as page "
                     "text at all, because they are only the fallback message for people "
                     "without scripts, and they go on and on and on and on and on.</noscript><script>");
        for (i = 0; i < 300; i++) strcat(page, "function f(){return 1;} ");
        strcat(page, "</script></body></html>");
        expect("single-page app shell", page, PF_STYLE_SCRIPT);
    }

    expect("app shell made of external scripts only",
           "<!doctype html><html><body><div id=app></div>"
           "<script src=a.js></script><script src=b.js></script><script src=c.js></script>"
           "</body></html>", PF_STYLE_SCRIPT);

    /* traps */
    expect("tags inside a comment do not count",
           "<!doctype html><html><head><meta name=viewport content=x></head><body>"
           "<!-- <center><font><table width=1 bgcolor=red><body bgcolor=red> -->"
           "<header>h</header><p>words words words</p></body></html>", PF_STYLE_MODERN);
    expect("tags inside a script do not count",
           "<!doctype html><html><head><meta name=viewport content=x>"
           "<script>document.write('<center><font><table width=1 bgcolor=red>')</script>"
           "</head><body><nav>n</nav><p>words words words</p></body></html>", PF_STYLE_MODERN);
    expect("attribute value that looks like an attribute name",
           "<!doctype html><html><head><meta name=viewport content=x></head>"
           "<body class=\"a\" data-x=\"text/javascript link\"><main>m</main><p>hello words</p>"
           "</body></html>", PF_STYLE_MODERN);
    expect("unterminated tag at the end", "<html><body><p>hi<table width=", PF_STYLE_CLASSIC);
    expect("unterminated comment", "<html><body><!-- never closed <header>", PF_STYLE_CLASSIC);
    expect("lone < in text", "<html><body>1 < 2 and 3 <4</body></html>", PF_STYLE_CLASSIC);

    /* only the first 512 KB is read: evidence after that is ignored */
    big = (char *)malloc(700 * 1024 + 200);
    if (big) {
        strcpy(big, "<html><body bgcolor=black><center><font>old</font></center>");
        for (i = strlen(big); i < 600 * 1024; i++) big[i] = 'x';
        big[i] = '\0';
        strcat(big, "<!doctype html><meta name=viewport content=x><header></header><nav></nav>"
                    "<main></main><section></section></body></html>");
        pf_detect_page(big, strlen(big), &d);
        if (d.style == PF_STYLE_CLASSIC && d.modern == 0) printf("  PASS: scan stops at 512 KB\n");
        else { printf("  FAIL: scan stops at 512 KB (modern %d)\n", d.modern); fails++; }
        free(big);
    }

    /* names */
    if (strcmp(pf_detect_style_name(PF_STYLE_CLASSIC), "Classic layout") == 0 &&
        strcmp(pf_detect_style_name(PF_STYLE_MODERN), "Modern layout") == 0 &&
        strcmp(pf_detect_style_name(PF_STYLE_SCRIPT), "Needs JavaScript") == 0)
        printf("  PASS: style names\n");
    else { printf("  FAIL: style names\n"); fails++; }

    printf("\n%s\n", fails ? "SOME TESTS FAILED" : "ALL PASS");
    return fails ? 1 : 0;
}
