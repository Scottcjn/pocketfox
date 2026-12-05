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

/* Page mode with options: needle present (want=1) or absent (want=0). */
static void expect_page(const char *html, unsigned opts, const char *needle, int want,
                        const char *label) {
    PfPage *pg = pf_render_page_opts(html, strlen(html), opts);
    int ok = pg && ((strstr(pg->text, needle) != NULL) == want);
    printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", label);
    if (!ok) { fails++; printf("        got: [%s]\n", pg ? pg->text : "(null)"); }
    pf_page_free(pg);
}

/* Some span covers exactly `text` and has all bits of `style`. */
static void expect_span(const char *html, const char *text, unsigned style, const char *label) {
    PfPage *pg = pf_render_page(html, strlen(html));
    size_t k;
    int ok = 0;
    for (k = 0; pg && k < pg->nspans; k++) {
        PfSpan *sp = &pg->spans[k];
        if (sp->end - sp->start == strlen(text) &&
            strncmp(pg->text + sp->start, text, strlen(text)) == 0 &&
            (sp->style & style) == style) ok = 1;
    }
    printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", label);
    if (!ok) { fails++; printf("        text: [%s], %lu spans\n", pg ? pg->text : "(null)",
                               pg ? (unsigned long)pg->nspans : 0UL); }
    pf_page_free(pg);
}

static void check(int ok, const char *label) {
    printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", label);
    if (!ok) fails++;
}

static PfPage *page_of(const char *h) { return pf_render_page(h, strlen(h)); }

static int str_is(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

static void test_full_forms(void) {
    char out[512];
    {
        const char *h = "<p>Sign in</p><form method=POST action=/login>"
                        "<input type=hidden name=goto value=news>"
                        "<label for=u>User name</label> <input id=u type=text name=acct required>"
                        "<label>Password <input type=password name=pw></label>"
                        "<input type=submit value=\"Log in\"></form><p>after</p>";
        PfPage *pg = page_of(h);
        PfForm *f = pg && pg->nforms == 1 ? &pg->forms[0] : NULL;
        check(f && f->method == PF_FORM_POST && !f->simple && !f->unsupported &&
              str_is(f->title, "Log in") && f->nfields == 4 &&
              f->fields[0].type == PF_FIELD_HIDDEN && str_is(f->fields[0].value, "news") &&
              f->fields[1].type == PF_FIELD_TEXT && str_is(f->fields[1].label, "User name") &&
              f->fields[1].required && !f->fields[2].required &&
              f->fields[2].type == PF_FIELD_PASSWORD && str_is(f->fields[2].label, "Password") &&
              f->fields[3].type == PF_FIELD_SUBMIT && str_is(f->fields[3].label, "Log in") &&
              str_is(f->fields[3].name, "") && str_is(f->action, "/login"),
              "login form: POST, not simple, fields and labels");
        check(pg && pg->nlinks == 1 && str_is(pg->links[0].href, PF_HREF_FORM "0") &&
              strstr(pg->text, "User name [Form: Log in]") &&
              strncmp(pg->text + pg->links[0].start, "[Form: Log in]", 14) == 0 &&
              !strstr(pg->text, "news"),
              "login form: one [Form: title] link at its first visible field, no values shown");
        check(f && pf_form_encode(f, NULL, NULL, -1, out, sizeof(out)) == 0 &&
              str_is(out, "goto=news&acct=&pw="),
              "encode with defaults: empty text fields sent, nameless submit never");
        {
            const char *vals[4] = { NULL, "scott b", "p&w=d\xc3\xa9", NULL };
            check(f && pf_form_encode(f, vals, NULL, 3, out, sizeof(out)) == 0 &&
                  str_is(out, "goto=news&acct=scott+b&pw=p%26w%3Dd%C3%A9"),
                  "encode overrides: spaces, & and =, UTF-8");
            check(f && pf_form_encode(f, vals, NULL, -1, out, 20) == -1 && out[0] == '\0',
                  "encode into a too-small buffer: -1 and empty");
        }
        pf_page_free(pg);
    }
    {
        const char *h = "<form><input placeholder=\"Your city\" name=city>"
                        "<input type=email name=mail aria-label=\"E-mail\">"
                        "<label><input type=checkbox name=keep> Keep me</label>"
                        "<input type=checkbox name=news value=yes checked>"
                        "<input type=radio name=size value=s checked><input type=radio name=size value=m>"
                        "<input type=radio name=size value=l>"
                        "<input type=text name=gone disabled><fieldset disabled><input name=gone2></fieldset>"
                        "<input type=date name=when value=2026-12-05>"
                        "<input type=submit name=go value=Go><input type=image name=pic src=x.png>"
                        "<input type=file name=up form=other></form>";
        PfPage *pg = page_of(h);
        PfForm *f = pg && pg->nforms == 1 ? &pg->forms[0] : NULL;
        int ck[10];
        size_t k;
        check(f && f->unsupported && f->nfields == 10 &&
              str_is(f->fields[0].label, "Your city") && str_is(f->fields[1].label, "E-mail") &&
              f->fields[1].type == PF_FIELD_EMAIL &&
              f->fields[2].type == PF_FIELD_CHECKBOX && str_is(f->fields[2].value, "on") &&
              !f->fields[2].checked && str_is(f->fields[2].label, "Keep me") &&
              f->fields[3].checked && str_is(f->fields[3].value, "yes") &&
              str_is(f->fields[3].label, "news") &&
              f->fields[4].type == PF_FIELD_RADIO && f->fields[4].checked && !f->fields[5].checked &&
              f->fields[7].type == PF_FIELD_TEXT && str_is(f->fields[7].name, "when") &&
              f->fields[9].image && str_is(f->fields[9].label, "Submit") &&
              str_is(f->title, "Go"),
              "labels by placeholder/aria-label/enclosing label/name; checkbox default on; disabled skipped; date->TEXT");
        check(pg && strstr(pg->text, "[Form: Go (can't be sent)]") && pg->nlinks == 0,
              "file input: unsupported, plain text, no link");
        check(f && pf_form_encode(f, NULL, NULL, 8, out, sizeof(out)) == 0 &&
              str_is(out, "city=&mail=&news=yes&size=s&when=2026-12-05&go=Go"),
              "encode defaults: checked boxes, one radio, chosen submit");
        for (k = 0; f && k < 10; k++) ck[k] = f->fields[k].checked;
        ck[2] = 1; ck[3] = 0; ck[4] = 0; ck[6] = 1;
        check(f && pf_form_encode(f, NULL, ck, 9, out, sizeof(out)) == 0 &&
              str_is(out, "city=&mail=&keep=on&size=l&when=2026-12-05&pic.x=0&pic.y=0"),
              "encode checked[] overrides: radio group sends only the checked one; image submit");
        pf_page_free(pg);
    }
    {
        const char *h = "<form method=get action=/s><select name=lang>"
                        "<optgroup label=Euro><option value=en>English<option selected value=fr>Fran&ccedil;ais &amp; co"
                        "</optgroup><option>Plain text</option><option disabled>Off</option></select>"
                        "<textarea name=msg>\nline 1 &lt;b&gt;\n<b>raw</b>  </textarea>"
                        "<button type=submit name=act value=send>Send <b>it</b></button></form>";
        PfPage *pg = page_of(h);
        PfForm *f = pg && pg->nforms == 1 ? &pg->forms[0] : NULL;
        PfField *sel = f && f->nfields == 3 ? &f->fields[0] : NULL;
        int ck[3] = { 2, 0, 0 };
        const char *vals[3] = { NULL, "a\nb", NULL };
        check(sel && sel->type == PF_FIELD_SELECT && sel->noptions == 3 && sel->checked == 1 &&
              str_is(sel->option_values[0], "en") && str_is(sel->options[1], "Fran&ccedil;ais & co") &&
              str_is(sel->option_values[1], "fr") && str_is(sel->value, "fr") &&
              str_is(sel->options[2], "Plain text") && str_is(sel->option_values[2], "Plain text"),
              "select: explicit values, selected, value defaults to text, disabled option skipped");
        check(f && f->nfields == 3 && f->fields[1].type == PF_FIELD_TEXTAREA &&
              str_is(f->fields[1].value, "line 1 <b>\n<b>raw</b>  ") &&
              f->fields[2].type == PF_FIELD_SUBMIT && str_is(f->fields[2].label, "Send it") &&
              str_is(f->title, "Send it") && f->method == PF_FORM_GET && !f->simple,
              "textarea text with entities; button text as label and title");
        check(f && pf_form_encode(f, NULL, NULL, 2, out, sizeof(out)) == 0 &&
              str_is(out, "lang=fr&msg=line+1+%3Cb%3E%0D%0A%3Cb%3Eraw%3C%2Fb%3E++&act=send"),
              "encode: select value, textarea line breaks as CRLF, button submit");
        check(f && pf_form_encode(f, vals, ck, -1, out, sizeof(out)) == 0 &&
              str_is(out, "lang=Plain+text&msg=a%0D%0Ab"),
              "encode: chosen option index and textarea override");
        check(pg && strstr(pg->text, "[Form: Send it]") && !strstr(pg->text, "English") &&
              !strstr(pg->text, "line 1"), "select and textarea text not shown as page text");
        pf_page_free(pg);
    }
    {
        const char *h = "<form method=post enctype=\"multipart/form-data\"><fieldset><legend>Upload a &quot;photo&quot;</legend>"
                        "<input name=t></fieldset></form>";
        PfPage *pg = page_of(h);
        check(pg && pg->nforms == 1 && pg->forms[0].unsupported &&
              str_is(pg->forms[0].title, "Upload a \"photo\"") &&
              strstr(pg->text, "[Form: Upload a \"photo\" (can't be sent)]") && pg->nlinks == 0,
              "multipart enctype: unsupported; title from legend");
        pf_page_free(pg);
    }
    {
        const char *h = "<p>a</p><form method=post action=/x><input type=hidden name=t value=1></form><p>b</p>";
        PfPage *pg = page_of(h);
        check(pg && pg->nforms == 1 && pg->nlinks == 0 && strncmp(pg->text, "a\n\nb", 4) == 0 &&
              !strstr(pg->text, "Form"),
              "hidden-only form renders nothing");
        pf_page_free(pg);
    }
    {
        const char *h = "<form aria-label=\"Newsletter\" method=post><div style=\"display:none\"><input name=hp></div>"
                        "<p>Join:</p><input type=email name=e></form>";
        PfPage *pg = page_of(h);
        check(pg && pg->nlinks == 1 && strstr(pg->text, "Join:\n\n[Form: Newsletter]"),
              "title from aria-label; placed at the first shown field, not a hidden honeypot");
        pf_page_free(pg);
    }
    {
        const char *h = "<form action=/a><input name=q></form><form action=/b method=post>"
                        "<form action=/nested><input name=x></form><input name=y>";
        PfPage *pg = page_of(h);
        check(pg && pg->nforms == 2 && pg->forms[0].simple && !pg->forms[1].simple &&
              pg->forms[1].nfields == 1 && str_is(pg->forms[1].fields[0].name, "x") &&
              pg->nlinks == 2 && str_is(pg->links[1].href, PF_HREF_FORM "1"),
              "nested <form> ignored; form runs to its </form>; field after it is outside");
        pf_page_free(pg);
    }
    {
        const char *h = "<form><input name=q><input name=where></form>";
        PfPage *pg = page_of(h);
        check(pg && pg->nforms == 1 && !pg->forms[0].simple && str_is(pg->forms[0].field, "q") &&
              strstr(pg->text, "[Form: Form]"), "GET form with two text fields is not simple");
        pf_page_free(pg);
    }
    check(pf_form_get_url("https://x.org/s?old=1#frag", "a=1&b=2", out, sizeof(out)) == 0 &&
          str_is(out, "https://x.org/s?a=1&b=2"), "pf_form_get_url replaces the query");
    check(pf_form_get_url("https://x.org/s#frag", "q=", out, sizeof(out)) == 0 &&
          str_is(out, "https://x.org/s?q="), "pf_form_get_url drops the fragment");
    check(pf_form_get_url("https://x.org/s", "q=long", out, 10) == -1 && out[0] == '\0',
          "pf_form_get_url too small: -1 and empty");
    {
        char *h = (char *)malloc(70 * 64 + 1);
        PfPage *pg;
        int k;
        h[0] = '\0';
        for (k = 0; k < 70; k++) sprintf(h + strlen(h), "<form method=post><input name=f%d></form>", k);
        pg = page_of(h);
        check(pg && pg->nforms == PF_MAX_FORMS && pg->nlinks == PF_MAX_FORMS &&
              str_is(pg->forms[63].fields[0].name, "f63"), "70 forms: the first 64 kept");
        pf_page_free(pg);
        free(h);
    }
    {
        /* 300 fields and 600 options: capped, no crash */
        size_t cap = 300 * 24 + 600 * 24 + 200, k;
        char *h = (char *)malloc(cap);
        PfPage *pg;
        strcpy(h, "<form method=post><select name=s>");
        for (k = 0; k < 600; k++) sprintf(h + strlen(h), "<option>o%lu", (unsigned long)k);
        strcat(h, "</select>");
        for (k = 0; k < 300; k++) sprintf(h + strlen(h), "<input name=n%lu>", (unsigned long)k);
        strcat(h, "</form>");
        pg = page_of(h);
        check(pg && pg->nforms == 1 && pg->forms[0].nfields == PF_MAX_FIELDS &&
              pg->forms[0].fields[0].noptions == PF_MAX_OPTIONS, "field and option caps");
        pf_page_free(pg);
        free(h);
    }
    {
        /* unterminated form tag and textarea at the end of the buffer */
        const char *hs[3] = { "<form method=post><textarea name=t>abc", "<form><select name=s><option>a",
                              "<form" };
        int k, ok = 1;
        for (k = 0; k < 3; k++) {
            PfPage *pg = pf_render_page(hs[k], strlen(hs[k]));
            if (!pg) ok = 0;
            pf_page_free(pg);
        }
        check(ok, "truncated forms stay in bounds");
    }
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
    expect_link("<a href=\"/img\"><img src=x.png width=16></a>", 0, "[link]", "/img",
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

    /* 4. element stack: whitespace, blocks, tables, hidden content */
    expect_page("<p>a\n     b</p>", 0, "a b", 1, "whitespace run collapses to one space");
    expect_page("<div>\n   <p>x</p>\n   </div>", 0, " x", 0, "no space at the start of a line");
    expect_page("<pre>a\n  b</pre>", 0, "a\n  b", 1, "<pre> keeps whitespace");
    expect_page("<table><tr><td>1.</td><td>x</td></tr><tr><td>y</td></tr></table>", 0,
                "1.   x\ny", 1, "table cells spaced, rows broken");
    expect_page("<table><tr><td>1.</td><td><center><a href=\"/v\">x</a></center></td></tr></table>",
                0, "1.   x", 1, "block at start of a cell keeps the row together");
    expect_page("<html><head><title>T</title><style>p{}</style></head><body>B</body></html>",
                0, "T", 0, "<head> and <title> not in the page text");
    expect_page("<p hidden>no</p><p>yes</p>", 0, "no", 0, "hidden attribute");
    expect_page("<div aria-hidden=\"true\">no</div>yes", 0, "no", 0, "aria-hidden=true");
    expect_page("<span style=\"display: none\">no</span>yes", 0, "no", 0, "inline display:none");
    expect_page("<span class=\"a sr-only\">no</span>yes", 0, "no", 0, "sr-only class");
    expect_page("<div class=\"lang-dropdown\"><a href=\"/fr\">Fran\xc3\xa7" "ais</a></div>yes", 0,
                "Fran", 0, "collapsed dropdown menu skipped");
    expect_page("<svg><text>no</text></svg><button>no</button>yes", 0, "no", 0,
                "svg and button produce no text");
    expect_page("<noscript>needs js</noscript>", 0, "needs js", 1, "<noscript> shown (no JS here)");
    expect_page("<!-- <p>no</p> -->yes", 0, "no", 0, "comments skipped");
    expect_page("<script>if (a<b) document.write('</scr'+'ipt>no');</script>yes", 0, "no", 0,
                "script skipped to its real close tag");
    expect_page("a < b", 0, "a < b", 1, "literal < kept");
    expect_page("<ol><li>a<li>b</ol>", 0, " 1. a\n 2. b", 1, "ordered list numbered");
    expect_page("<ul><li>a<li>b</ul>", 0, " - a\n - b", 1, "unclosed <li> ends at the next");
    expect_page("<p>&ldquo;hi&rdquo; &bull; x&shy;y</p>", 0, "\xe2\x80\x9chi\xe2\x80\x9d \xe2\x80\xa2 xy",
                1, "curly quotes, bullet, soft hyphen");

    /* 5. reader mode */
    {
        const char *h = "<nav>menu</nav><main><h1>T</h1><p>body</p><aside>ad</aside></main>"
                        "<footer>foot</footer>";
        PfPage *pg = pf_render_page_opts(h, strlen(h), PF_OPT_READER);
        int ok = pg && pg->reader == 1 && strstr(pg->text, "body") && !strstr(pg->text, "menu") &&
                 !strstr(pg->text, "foot") && !strstr(pg->text, "ad");
        printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", "reader mode keeps <main>, drops nav/aside/footer");
        if (!ok) { fails++; printf("        got: [%s]\n", pg ? pg->text : "(null)"); }
        pf_page_free(pg);
    }
    expect_page("<nav>menu</nav><p>body</p>", PF_OPT_READER, "menu", 1,
                "reader mode without <main>/<article> shows the whole page");
    expect_page("<div role=\"main\">body</div><div>side</div>", PF_OPT_READER, "side", 0,
                "role=main is a reader root");

    /* 6. styles and link labels */
    expect_span("<p>a <b>bold</b> c</p>", "bold", PF_BOLD, "<b> -> bold span");
    expect_span("<p><em>it</em></p>", "it", PF_ITALIC, "<em> -> italic span");
    expect_span("<p>x <code>c()</code></p>", "c()", PF_MONO, "<code> -> mono span");
    expect_span("<h2>Head</h2>", "Head", PF_BOLD | PF_HEADING(2), "<h2> -> bold heading level 2");
    expect_link("<a href=\"/s\" aria-label=\"Search\"><svg></svg></a>", 0, "Search", "/s",
                "icon link named by aria-label");
    expect_link("<a href=\"/i\"><img src=l.png alt=\"Acme Corp\"></a>", 0, "Acme Corp", "/i",
                "image link named by its alt text");
    expect_link("<a href=\"/c\"><img alt=\"Photo\"><h3>Story</h3></a>", 0, "Story", "/c",
                "alt text not shown when the link has text");
    expect_nlinks("<a href=\"/vote\"><div class=\"arrow\"></div></a>", 0,
                  "text-less, image-less icon link left out");
    {
        const char *h = "\xc3\xa9<b>x</b>\xf0\x9f\x98\x80y";
        PfPage *pg = pf_render_page(h, strlen(h));
        size_t off[3] = { 7, 0, 2 };
        unsigned long u[3];
        /* bytes: e-acute(0-1) x(2) emoji(3-6) y(7); UTF-16 units: 1, 1, 2, 1 */
        int ok = pg && pf_utf16_offsets(pg, off, u, 3) == 0 && u[0] == 4 && u[1] == 0 && u[2] == 1;
        printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", "pf_utf16_offsets in any order");
        if (!ok) { fails++; printf("        got %lu %lu %lu\n", u[0], u[1], u[2]); }
        pf_page_free(pg);
    }

    /* 7. forms and images (page mode) */
    {
        const char *h = "<form action=\"/w/index.php\" method=get>"
                        "<input type=hidden name=title value=\"Special:Search\">"
                        "<input type=search name=search placeholder=\"Search Wikipedia\">"
                        "<input type=hidden name=go value=Go><input type=submit value=Search></form>";
        PfPage *pg = pf_render_page(h, strlen(h));
        char url[512];
        int ok = pg && pg->nforms == 1 && pg->nlinks == 1 &&
                 strcmp(pg->links[0].href, PF_HREF_FORM "0") == 0 &&
                 strstr(pg->text, "[Search Wikipedia ...]") &&
                 strcmp(pg->forms[0].field, "search") == 0 &&
                 strcmp(pg->forms[0].hidden, "title=Special%3ASearch&go=Go") == 0 &&
                 pf_form_url("https://en.wikipedia.org/w/index.php?old=1", &pg->forms[0],
                             "power mac & G5", url, sizeof(url)) == 0 &&
                 strcmp(url, "https://en.wikipedia.org/w/index.php?title=Special%3ASearch&go=Go"
                             "&search=power+mac+%26+G5") == 0;
        printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", "GET search form: link, hidden fields, submit URL");
        if (!ok) { fails++; if (pg) printf("        text [%s] nforms %lu\n", pg->text, (unsigned long)pg->nforms); }
        pf_page_free(pg);
    }
    /* full forms (these two used to show nothing) */
    expect_link("<form method=post action=/login><input name=user></form>", 0, "[Form: Form]",
                PF_HREF_FORM "0", "POST form: [Form: ...] control");
    expect_link("<form><input type=checkbox name=c></form>", 0, "[Form: Form]",
                PF_HREF_FORM "0", "form without a text field: [Form: ...] control");
    {
        char out[64];
        int ok = pf_urlencode("a b&c=\xc3\xa9~", out, sizeof(out)) != (size_t)-1 &&
                 strcmp(out, "a+b%26c%3D%C3%A9%7E") == 0 &&
                 pf_urlencode("toolong", out, 4) == (size_t)-1 && out[0] == '\0';
        printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", "urlencode, and refusing to truncate");
        if (!ok) fails++;
    }
    expect_link("<p>x</p><img src=\"/a.jpg\" alt=\"A cat\">", 0, "[image: A cat]", PF_HREF_IMAGE "/a.jpg",
                "standalone image becomes an [image] control");
    expect_link("<img src=s.jpg srcset=\"big.jpg 2000w, mid.jpg 640w, small.jpg 320w\">", 0, "[image]",
                PF_HREF_IMAGE "mid.jpg", "srcset: smallest >= 400 px");
    expect_link("<img src=\"data:image/gif;base64,R0l\" data-src=\"/lazy.jpg\">", 0, "[image]",
                PF_HREF_IMAGE "/lazy.jpg", "lazy-loaded image uses data-src");
    expect_nlinks("<img src=/px.gif width=1 height=1><img src=/i.svg><img src=/icon.png width=16>", 0,
                  "tracking pixel, SVG and icon left out");
    expect_link("<a href=/home><img src=/logo.png alt=Home></a>", 0, "Home", "/home",
                "image inside a link still names the link");
    expect_link("<a href=\"/wiki/File:G5.jpg\"><img src=\"//up.org/g5.jpg\" width=250 height=200></a>", 0,
                "[image]", PF_HREF_IMAGE "//up.org/g5.jpg", "unnamed image link offers the image");
    expect_link("<a href=/x><img src=/i.svg></a>", 0, "[link]", "/x", "unnamed SVG link stays [link]");
    {
        /* alt text cut must not split a UTF-8 character */
        char h[512];
        PfPage *pg;
        int k, ok;
        strcpy(h, "<img src=/x.jpg alt=\"");
        for (k = 0; k < 40; k++) strcat(h, "\xd0\x96");      /* 80 bytes of Cyrillic Zhe */
        strcat(h, "\">");
        pg = pf_render_page(h, strlen(h));
        ok = pg && pg->nlinks == 1;
        if (ok) {   /* valid UTF-8 throughout */
            const unsigned char *t = (const unsigned char *)pg->text;
            size_t i = 0;
            while (t[i] && ok) {
                int len = t[i] < 0x80 ? 1 : (t[i] >> 5) == 6 ? 2 : (t[i] >> 4) == 14 ? 3 : (t[i] >> 3) == 30 ? 4 : 0;
                int q;
                if (!len) ok = 0;
                for (q = 1; ok && q < len; q++) if ((t[i + q] & 0xC0) != 0x80) ok = 0;
                i += len ? len : 1;
            }
        }
        printf(ok ? "  PASS: %s\n" : "  FAIL: %s\n", "long non-ASCII alt text shortened on a character boundary");
        if (!ok) { fails++; if (pg) printf("        [%s]\n", pg->text); }
        pf_page_free(pg);
    }
    expect_nlinks("<h2>History<span class=\"mw-editsection\"><span class=\"mw-editsection-bracket\">[</span>"
                  "<a href=\"/w/index.php?action=edit\">edit</a>]</span></h2>", 0, "MediaWiki [edit] links left out");
    /* generic alt text counts as no alt text */
    expect_link("<a href=/x><img src=/i.svg alt=\"Icon\"></a>", 0, "[link]", "/x",
                "generic alt 'icon' does not name a link");
    expect_link("<a href=/x><img src=/p.jpg width=300 alt=PHOTO></a>", 0, "[image]",
                PF_HREF_IMAGE "/p.jpg", "generic alt is case-insensitive, picture offered");
    expect_link("<a href=/x><img src=/i.svg alt=\"icon of a book\"></a>", 0, "icon of a book", "/x",
                "generic word inside longer alt still names the link");
    expect_link("<img src=/p.jpg alt=image>", 0, "[image]", PF_HREF_IMAGE "/p.jpg",
                "standalone image with generic alt");
    /* nameless image links to MediaWiki file pages are decorations */
    expect_nlinks("<a href=\"/wiki/File:Q.svg\"><img src=/q.svg alt=icon></a>", 0,
                  "File: page image link left out");
    expect_nlinks("<a href=\"https://en.wikipedia.org/wiki/Image:Q.png\"><img src=/q.png width=16></a>", 0,
                  "Image: page image link left out");
    expect_link("<a href=\"/wiki/Cat\"><img src=/q.svg></a>", 0, "[link]", "/wiki/Cat",
                "other nameless image link keeps [link]");
    /* image link repeating a neighbouring link's href */
    expect_nlinks("<a href=/story><img src=/s.jpg alt=\"A woman\"></a>\n<a href=/story>Headline</a>", 1,
                  "alt-only photo link before same-href text link dropped");
    expect_link("<a href=/story><img src=/s.jpg alt=\"A woman\"></a><div><a href=/story>Headline</a></div>",
                0, "Headline", "/story", "headline link kept after dropped photo link");
    expect_nlinks("<a href=/story>Headline</a> <a href=/story><img src=/s.jpg alt=\"A woman\"></a>", 1,
                  "alt-only photo link after same-href text link dropped");
    expect_nlinks("<a href=/story><img src=/s.jpg alt=\"A woman\"></a> and <a href=/story>Headline</a>", 2,
                  "text between links: both kept");
    expect_nlinks("<a href=/one><img src=/s.jpg alt=\"A woman\"></a><a href=/two>Headline</a>", 2,
                  "different hrefs: both kept");
    test_full_forms();
    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
