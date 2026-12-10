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
    {   /* data-pocketfox-key: set by the browser when scripts run */
        const char *h = "<form data-pocketfox-key=7 action=/a>"
                        "<input name=q data-pocketfox-key=12>"
                        "<input name=r data-pocketfox-key=x1>"
                        "<input name=s data-pocketfox-key=9999999999>"
                        "<input name=t><button data-pocketfox-key=\" 3 \">Go</button></form>";
        PfPage *pg = page_of(h);
        PfForm *f = pg && pg->nforms == 1 ? &pg->forms[0] : NULL;
        check(f && f->key == 7 && f->nfields == 5 && f->fields[0].key == 12 &&
              f->fields[1].key == -1 && f->fields[2].key == -1 &&
              f->fields[3].key == -1 && f->fields[4].key == 3,
              "form and field keys read from data-pocketfox-key");
        pf_page_free(pg);
        pg = page_of("<form action=/b><input name=q></form>");
        f = pg && pg->nforms == 1 ? &pg->forms[0] : NULL;
        check(f && f->key == -1 && f->nfields == 1 && f->fields[0].key == -1,
              "no key attribute: -1");
        pf_page_free(pg);
    }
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

/* ---- classic layout mode (PF_OPT_LAYOUT) -------------------------------- */

static int utf8_ok(const char *s, size_t n) {
    const unsigned char *t = (const unsigned char *)s;
    size_t i = 0;
    while (i < n) {
        unsigned char c = t[i];
        size_t l = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3 :
                   (c >= 0xF0 && c <= 0xF4) ? 4 : 0, q;
        if (!l || i + l > n) return 0;
        for (q = 1; q < l; q++) if ((t[i + q] & 0xC0) != 0x80) return 0;
        if (c == 0xE0 && t[i + 1] < 0xA0) return 0;
        if (c == 0xED && t[i + 1] >= 0xA0) return 0;
        if (c == 0xF0 && t[i + 1] < 0x90) return 0;
        if (c == 0xF4 && t[i + 1] >= 0x90) return 0;
        i += l;
    }
    return 1;
}

static int para_start(const PfPage *pg, size_t p) { return p == 0 || pg->text[p - 1] == '\n'; }

/* Text span of table t: [first cell start, last cell end); 0 if no cells. */
static int table_span(const PfPage *pg, int t, size_t *s, size_t *e) {
    size_t k;
    int any = 0;
    for (k = 0; k < pg->ncells; k++)
        if (pg->cells[k].table == t) {
            if (!any) *s = pg->cells[k].start;
            *e = pg->cells[k].end;
            any = 1;
        }
    return any;
}

/* Every structural promise of layout mode. Returns NULL or what is wrong. */
static const char *lay_invariants(const PfPage *pg) {
    size_t n = pg->text_len, k, m;
    if (strlen(pg->text) > n) return "text longer than text_len";
    if (!utf8_ok(pg->text, n)) return "text not valid UTF-8";
    for (k = 0; k < pg->nlinks; k++) {
        const PfLink *l = &pg->links[k];
        if (l->start >= l->end || l->end > n) return "link range";
        if (k && l->start < pg->links[k - 1].end) return "links overlap or out of order";
    }
    for (k = 0; k < pg->nspans; k++)
        if (pg->spans[k].start > pg->spans[k].end || pg->spans[k].end > n) return "span range";
    for (k = 0; k < pg->nimages; k++) {
        const PfImage *im = &pg->images[k];
        if (im->pos + 3 > n || memcmp(pg->text + im->pos, "\xef\xbf\xbc", 3)) return "placeholder bytes";
        if (k && im->pos < pg->images[k - 1].pos + 3) return "images out of order";
        if (!im->src || !im->src[0] || !im->alt) return "image src/alt";
    }
    for (k = 0; k < pg->naligns; k++) {
        const PfAlign *a = &pg->aligns[k];
        if (a->start >= a->end || a->end > n) return "align range";
        if (!para_start(pg, a->start) || !(a->end == n || pg->text[a->end - 1] == '\n'))
            return "align not whole paragraphs";
        for (m = k + 1; m < pg->naligns; m++) {
            const PfAlign *b = &pg->aligns[m];
            if (b->start <= a->start && b->end >= a->end && (b->start != a->start || b->end != a->end))
                return "align after one it is nested in";
        }
    }
    for (k = 0; k < pg->nfonts; k++) {
        const PfFont *f = &pg->fonts[k];
        if (f->start >= f->end || f->end > n || f->size < 0 || f->size > 7) return "font range";
        for (m = k + 1; m < pg->nfonts; m++) {
            const PfFont *b = &pg->fonts[m];
            if (b->start <= f->start && b->end >= f->end && (b->start != f->start || b->end != f->end))
                return "font after one it is nested in";
        }
    }
    for (k = 0; k < pg->ncells; k++) {
        const PfCell *c = &pg->cells[k];
        if (c->table < 0 || (size_t)c->table >= pg->ntables) return "cell table index";
        if (c->start >= c->end || c->end > n || pg->text[c->end - 1] != '\n') return "cell must end with \\n";
        if (!para_start(pg, c->start)) return "cell not at paragraph start";
        if (k && c->start < pg->cells[k - 1].start) return "cells not in document order";
    }
    for (k = 0; k < pg->ntables; k++) {
        const PfTable *t = &pg->tables[k];
        size_t ts = 0, te = 0, prev_end = 0, q;
        int first = 1;
        unsigned char *occ;
        if (!table_span(pg, (int)k, &ts, &te)) return "table without cells";
        if (t->nrows < 1 || t->ncols < 1) return "table size";
        if (t->align < 0 || t->align > 2) return "table align";
        if ((double)t->nrows * t->ncols > 4e6) return "grid too big to check";
        occ = (unsigned char *)calloc((size_t)t->nrows * (size_t)t->ncols, 1);
        if (!occ) return "oom";
        for (m = 0; m < pg->ncells; m++) {
            const PfCell *c = &pg->cells[m];
            int rr, cc;
            if (c->table != (int)k) continue;
            if (!first && c->start != prev_end) { free(occ); return "table text outside its cells"; }
            first = 0;
            prev_end = c->end;
            if (c->row < 0 || c->col < 0 || c->rowspan < 1 || c->colspan < 1 ||
                c->row + c->rowspan > t->nrows || c->col + c->colspan > t->ncols) { free(occ); return "cell grid position"; }
            for (rr = c->row; rr < c->row + c->rowspan; rr++)
                for (cc = c->col; cc < c->col + c->colspan; cc++) {
                    if (occ[(size_t)rr * t->ncols + cc]) { free(occ); return "cells overlap in the grid"; }
                    occ[(size_t)rr * t->ncols + cc] = 1;
                }
        }
        free(occ);
        if (!para_start(pg, ts)) return "table not at paragraph start";
        if (t->parent_cell >= (int)pg->ncells) return "parent_cell index";
        if (t->parent_cell >= 0) {
            const PfCell *p = &pg->cells[t->parent_cell];
            if (p->table == (int)k || ts < p->start || te > p->end) return "nested table outside parent cell";
        }
        /* any other table overlapping this one must nest properly, in a cell */
        for (q = 0; q < pg->ntables; q++) {
            size_t s2, e2;
            if (q == k || !table_span(pg, (int)q, &s2, &e2)) continue;
            if (e2 <= ts || s2 >= te) continue;
            if (s2 >= ts && e2 <= te) {   /* q inside k: inside one cell of k, and parent chain reaches k */
                int pc = pg->tables[q].parent_cell, ok = 0;
                while (pc >= 0) {
                    if (pg->cells[pc].table == (int)k) { ok = s2 >= pg->cells[pc].start && e2 <= pg->cells[pc].end; break; }
                    pc = pg->tables[pg->cells[pc].table].parent_cell;
                }
                /* the same span (a cell holding only a table): either may be the outer one */
                for (pc = pg->tables[k].parent_cell; !ok && s2 == ts && e2 == te && pc >= 0;
                     pc = pg->tables[pg->cells[pc].table].parent_cell)
                    if (pg->cells[pc].table == (int)q) ok = 1;
                if (!ok) return "nested table not inside a cell of its ancestor";
            } else if (!(ts >= s2 && te <= e2)) {
                return "tables partially overlap";
            }
        }
        /* align/font ranges never contain table text, except inside one cell */
        for (q = 0; q < pg->naligns + pg->nfonts; q++) {
            size_t rs = q < pg->naligns ? pg->aligns[q].start : pg->fonts[q - pg->naligns].start;
            size_t re = q < pg->naligns ? pg->aligns[q].end : pg->fonts[q - pg->naligns].end;
            int inside = 0;
            if (re <= ts || rs >= te) continue;
            for (m = 0; m < pg->ncells; m++)
                if (pg->cells[m].table == (int)k && rs >= pg->cells[m].start && re <= pg->cells[m].end) inside = 1;
            if (!inside) return "align/font range crosses a table";
        }
    }
    return NULL;
}

static int ncheck_pages = 0;

/* Render in layout mode and run the invariant checker (len 0: strlen). */
static PfPage *lay_checked(const char *h, size_t len, const char *label) {
    PfPage *pg = pf_render_page_opts(h, len ? len : strlen(h), PF_OPT_LAYOUT);
    const char *why = pg ? lay_invariants(pg) : "NULL page";
    ncheck_pages++;
    if (why) {
        fails++;
        printf("  FAIL: invariant (%s): %s\n", label, why);
        if (pg) printf("        text: [%s]\n", pg->text);
    }
    return pg;
}

static const PfCell *find_cell(const PfPage *pg, int table, int row, int col) {
    size_t k;
    for (k = 0; pg && k < pg->ncells; k++)
        if (pg->cells[k].table == table && pg->cells[k].row == row && pg->cells[k].col == col) return &pg->cells[k];
    return NULL;
}

static int has_cell(const PfPage *pg, int table, int row, int col) { return find_cell(pg, table, row, col) != NULL; }

/* never NULL: a missing cell is a sentinel that matches no expectation */
static const PfCell *cell_at(const PfPage *pg, int table, int row, int col) {
    static PfCell none = { -99, -1, -1, -1, -1, -1, -1, -1, -1, -2, -1, (size_t)-1, (size_t)-1 };
    const PfCell *c = find_cell(pg, table, row, col);
    return c ? c : &none;
}

static int cell_is(const PfPage *pg, const PfCell *c, const char *text) {
    return c && c->end - c->start == strlen(text) && !memcmp(pg->text + c->start, text, strlen(text));
}

static int has_text(const PfPage *pg, size_t s, size_t e, const char *t) {
    return e - s == strlen(t) && !memcmp(pg->text + s, t, e - s);
}

#define PH "\xef\xbf\xbc"

static void test_layout(void) {
    PfPage *pg;
    /* body */
    pg = lay_checked("<body bgcolor=\"#000000\" text=#ff0000 link=\"ff4c4c\" vlink=Navy "
                     "background=\"img/s&amp;t.gif\"><body bgcolor=white text=blue>x", 0, "body");
    check(pg && pg->body.bgcolor == 0x000000 && pg->body.text == 0xff0000 && pg->body.link == 0xff4c4c &&
          pg->body.vlink == 0x000080 && pg->body.background && !strcmp(pg->body.background, "img/s&t.gif"),
          "layout: <body> colors (hex, bare hex, named), background decoded; first <body> wins");
    pf_page_free(pg);
    pg = lay_checked("<body bgcolor=#abc text=blurple link=\"\" vlink=\"#ff4c4c0\">x", 0, "body2");
    check(pg && pg->body.bgcolor == 0xaabbcc && pg->body.text == PF_NO_COLOR && pg->body.link == PF_NO_COLOR &&
          pg->body.vlink == 0xffc400 && !pg->body.background,
          "layout: #RGB, bad name and empty -> PF_NO_COLOR, lenient legacy hex");
    pf_page_free(pg);
    pg = lay_checked("<body bgcolor=chucknorris text=\"#zz\" link=Silver>x", 0, "body3");
    check(pg && pg->body.bgcolor == PF_NO_COLOR && pg->body.text == 0x000000 && pg->body.link == 0xc0c0c0,
          "layout: unhashed non-hex name rejected; '#' garbage parsed the legacy way");
    pf_page_free(pg);
    pg = page_of("<body bgcolor=red><table><tr><td><img src=a.gif></td></tr></table>");
    check(pg && pg->body.bgcolor == PF_NO_COLOR && pg->body.text == PF_NO_COLOR && !pg->images &&
          !pg->nimages && !pg->ntables && !pg->ncells && !pg->naligns && !pg->nfonts && !pg->body.background,
          "without the flag: no layout data, body colors PF_NO_COLOR");
    pf_page_free(pg);
    {   /* reader wins */
        const char *h = "<main><table><tr><td>a<td>b</table><img src=x.jpg></main>";
        PfPage *a = pf_render_page_opts(h, strlen(h), PF_OPT_READER);
        PfPage *b = pf_render_page_opts(h, strlen(h), PF_OPT_READER | PF_OPT_LAYOUT);
        check(a && b && !strcmp(a->text, b->text) && b->ntables == 0 && b->nimages == 0 && b->nlinks == a->nlinks,
              "layout ignored together with reader mode");
        pf_page_free(a); pf_page_free(b);
    }

    /* images */
    pg = lay_checked("<p>Go <a href=/home><img src=\"h&amp;1.gif\" width=40 height=30 border=0 alt=Home align=right></a>"
                     " now <img src=px.gif width=1 height=1><img src=s.gif width=1 height=50%><img alt=nosrc>"
                     "<a href=/t><img src=t.gif width=1 height=1></a></p>", 0, "images");
    check(pg && pg->nimages == 2 && !strstr(pg->text, "[image") && !strstr(pg->text, "Home") &&
          !memcmp(pg->text + pg->images[0].pos, PH, 3) && !strcmp(pg->images[0].src, "h&1.gif") &&
          !strcmp(pg->images[0].alt, "Home") && pg->images[0].width == 40 && pg->images[0].height == 30 &&
          pg->images[0].border == 0 && pg->images[0].align == PF_ALIGN_RIGHT &&
          !strcmp(pg->images[1].src, "s.gif") && pg->images[1].height == 0 && pg->images[1].border == -1 &&
          !strcmp(pg->images[1].alt, ""),
          "layout: images become U+FFFC + PfImage; tracking pixel and src-less image left out");
    check(pg && pg->nlinks >= 1 && !strcmp(pg->links[0].href, "/home") &&
          pg->links[0].start == pg->images[0].pos && pg->links[0].end == pg->images[0].pos + 3 &&
          !strstr(pg->text, "[link]") == 0,
          "layout: image-only link covers exactly its placeholder");
    check(pg && !strstr(pg->text, "Go [link]") && strncmp(pg->text, "Go " PH " now " PH, 13) == 0,
          "layout: placeholders inline in the text");
    pf_page_free(pg);
    pg = lay_checked("<a href=/x>see <img src=a.gif> here</a>", 0, "imglink");
    check(pg && pg->nlinks == 1 && has_text(pg, pg->links[0].start, pg->links[0].end, "see " PH " here") &&
          pg->nimages == 1 && pg->images[0].pos == 4, "layout: link covers text and image");
    pf_page_free(pg);
    {
        char *h = (char *)malloc(320 * 16 + 1);
        int k;
        h[0] = '\0';
        for (k = 0; k < 320; k++) strcat(h, "<img src=i.gif>");
        pg = lay_checked(h, strlen(h), "imgcap");
        check(pg && pg->nimages == PF_MAX_IMAGES, "layout: image cap 300");
        pf_page_free(pg);
        free(h);
    }

    /* <br> runs */
    pg = lay_checked("a<br><br><br><br>b", 0, "br");
    check(pg && !strcmp(pg->text, "a\n\n\n\nb"), "layout: runs of <br> kept");
    pf_page_free(pg);

    /* the Space Jam pattern: 5 columns, colspan/rowspan/valign/align */
    {
        const char *h =
            "<body bgcolor=black text=red><center><table width=500 border=0>"
            "<TR><TD colspan=5 align=right valign=top>\n</td></tr>\n"
            "<tr><td colspan=2 align=right valign=middle><br><br><br><a href=p1><img src=p1.gif></a></td>"
            "<td align=center valign=middle><a href=p2><img src=p2.gif></a></td>"
            "<td align=center valign=top><a href=p3><img src=p3.gif></a></td>"
            "<td align=center valign=bottom><br><br><a href=p4><img src=p4.gif></a></td></tr>\n"
            "<tr><td align=middle valign=top><br><br><a href=p5><img src=p5.gif></a></td>"
            "<td colspan=3 rowspan=2 align=right valign=middle><img src=logo.gif width=272 height=165></td>"
            "<td align=right valign=bottom><a href=p6><img src=p6.gif></a></td></tr>\n"
            "<tr><td align=center valign=bottom><a href=p7><img src=p7.gif></a></td>"
            "<td rowspan=2 align=center valign=top><br><br><a href=p8><img src=p8.gif></a></td></tr>\n"
            "<tr><td>\n</td><td align=center valign=top><a href=p9><img src=p9.gif></a></td>"
            "<td align=center valign=bottom><br><br><br><br><a href=p10><img src=p10.gif></a></td>"
            "<td align=center valign=middle><a href=p11><img src=p11.gif></a></td></tr></table>"
            "<br><font size=-1>small print</font></center>";
        const PfCell *c;
        int ok;
        pg = lay_checked(h, strlen(h), "spacejam");
        ok = pg && pg->ntables == 1 && pg->ncells == 14 && pg->tables[0].nrows == 5 && pg->tables[0].ncols == 5 &&
             pg->tables[0].align == PF_ALIGN_CENTER && pg->tables[0].width == 500 && pg->tables[0].border == 0 &&
             pg->tables[0].parent_cell == -1 && pg->nimages == 12;
        check(ok, "space jam: one 5x5 table, 14 cells, 12 images, centered by <center>");
        c = pg ? cell_at(pg, 0, 0, 0) : NULL;
        check(c && c->colspan == 5 && c->rowspan == 1 && c->align == PF_ALIGN_RIGHT && c->valign == PF_VALIGN_TOP &&
              cell_is(pg, c, "\n"), "space jam r0: colspan=5, empty cell is \"\\n\"");
        c = pg ? cell_at(pg, 0, 1, 0) : NULL;
        check(c && c->colspan == 2 && cell_is(pg, c, "\n\n\n" PH "\n") && c->valign == PF_VALIGN_MIDDLE,
              "space jam r1c0: colspan=2, <br> runs stagger the planet");
        check(pg && has_cell(pg, 0, 1, 2) && cell_at(pg, 0, 1, 3)->valign == PF_VALIGN_TOP &&
              cell_at(pg, 0, 1, 4)->valign == PF_VALIGN_BOTTOM && cell_is(pg, cell_at(pg, 0, 1, 4), "\n\n" PH "\n"),
              "space jam r1: c2, c3 top, c4 bottom");
        c = pg ? cell_at(pg, 0, 2, 1) : NULL;
        check(pg->nimages == 12 && c->rowspan == 2 && c->colspan == 3 && c->align == PF_ALIGN_RIGHT &&
              pg->images[5].pos == c->start && pg->images[5].width == 272,
              "space jam r2: logo cell rowspan=2 colspan=3 at c1");
        check(pg && cell_at(pg, 0, 2, 0)->align == PF_ALIGN_CENTER && has_cell(pg, 0, 2, 4) &&
              cell_at(pg, 0, 2, 4)->valign == PF_VALIGN_BOTTOM, "space jam r2: align=middle -> center; c4");
        c = pg ? cell_at(pg, 0, 3, 4) : NULL;
        check(pg && has_cell(pg, 0, 3, 0) && c->rowspan == 2 && c->valign == PF_VALIGN_TOP && !has_cell(pg, 0, 3, 1),
              "space jam r3: rowspan pushes the 2nd cell to c4");
        check(pg && cell_is(pg, cell_at(pg, 0, 4, 0), "\n") && has_cell(pg, 0, 4, 1) && has_cell(pg, 0, 4, 2) &&
              has_cell(pg, 0, 4, 3) && !has_cell(pg, 0, 4, 4) && cell_at(pg, 0, 4, 2)->valign == PF_VALIGN_BOTTOM,
              "space jam r4: four cells at c0..c3, c4 still taken");
        check(pg && pg->nlinks == 11 && pg->nfonts == 1 && pg->fonts[0].size == 2 &&
              has_text(pg, pg->fonts[0].start, pg->fonts[0].end, "small print") &&
              pg->body.bgcolor == 0 && pg->body.text == 0xff0000,
              "space jam: 11 image links, size -1 font, body colors");
        pf_page_free(pg);
    }

    /* occupancy: rowspans from earlier rows push cells right */
    pg = lay_checked("<table><tr><td rowspan=3>A<td>B<td rowspan=2>C<tr><td>D<td>E<tr><td>F<td>G</table>", 0, "occ");
    check(pg && pg->ncells == 7 && cell_is(pg, cell_at(pg, 0, 1, 1), "D\n") && cell_is(pg, cell_at(pg, 0, 1, 3), "E\n") &&
          cell_is(pg, cell_at(pg, 0, 2, 1), "F\n") && cell_is(pg, cell_at(pg, 0, 2, 2), "G\n") &&
          pg->tables[0].ncols == 4 && pg->tables[0].nrows == 3 && !strcmp(pg->text, "A\nB\nC\nD\nE\nF\nG\n"),
          "layout: rowspan occupancy pushes later cells right; unclosed td/tr");
    pf_page_free(pg);
    pg = lay_checked("<table><tr><td rowspan=0>A<td>B<tr><td>C<tr><td colspan=0>D<td rowspan=9>E</table>", 0, "rs0");
    check(pg && cell_at(pg, 0, 0, 0)->rowspan == 3 && cell_at(pg, 0, 2, 1)->colspan == 1 &&
          cell_at(pg, 0, 2, 2)->rowspan == 1 && pg->tables[0].nrows == 3,
          "layout: rowspan=0 and too-large rowspan stop at the last row; colspan=0 -> 1");
    pf_page_free(pg);
    pg = lay_checked("<table><thead><tr><td rowspan=5>H<td>h</thead><tbody><tr><td>b1<td>b2</tbody></table>", 0, "groups");
    check(pg && cell_at(pg, 0, 0, 0)->rowspan == 1 && cell_is(pg, cell_at(pg, 0, 1, 0), "b1\n"),
          "layout: rowspans do not cross row groups");
    pf_page_free(pg);
    pg = lay_checked("<table><tr><td>a<td rowspan=2>b<tr><td colspan=3>c</table>", 0, "csclamp");
    check(pg && cell_at(pg, 0, 1, 0)->colspan == 1 && pg->tables[0].ncols == 2,
          "layout: a colspan stops before a column taken by a rowspan");
    pf_page_free(pg);

    /* nested */
    pg = lay_checked("x<table border=1 cellpadding=4 bgcolor=#ccc align=right><tr><th>H<td>"
                     "<table width=\"80%\"><tr><td>in1<td>in2</table>after</table>y", 0, "nested");
    {
        int ok = pg && pg->ntables == 2 && pg->ncells == 4;
        if (ok) {
            const PfTable *o = &pg->tables[0], *in = &pg->tables[1];
            const PfCell *oc = &pg->cells[1];
            ok = o->parent_cell == -1 && o->border == 1 && o->cellpadding == 4 && o->cellspacing == -1 &&
                 o->bgcolor == 0xcccccc && o->align == PF_ALIGN_RIGHT && in->width_pct == 80 &&
                 in->parent_cell == 1 && oc->table == 0 && pg->cells[0].header &&
                 pg->cells[0].align == PF_ALIGN_CENTER && cell_is(pg, oc, "in1\nin2\nafter\n") &&
                 pg->cells[2].table == 1 && pg->cells[2].start == oc->start && pg->cells[3].end <= oc->end &&
                 !strcmp(pg->text, "x\nH\nin1\nin2\nafter\ny");
        }
        check(ok, "layout: nested table: parent_cell, ranges nested, th centered, text after starts a paragraph");
    }
    pf_page_free(pg);

    /* empty cells, stray text, implicit closes */
    pg = lay_checked("<table><tr><td></td><td> </td><td><p></p></td></tr></table>", 0, "empty");
    check(pg && pg->ncells == 3 && cell_is(pg, &pg->cells[0], "\n") && cell_is(pg, &pg->cells[1], "\n") &&
          cell_is(pg, &pg->cells[2], "\n"), "layout: empty cells are exactly \"\\n\"");
    pf_page_free(pg);
    pg = lay_checked("<p>top</p><table>  <tr> <td>a</td> lost <b>bold</b> <td>b</td></tr> tail <a href=/s>stray</a></table>z", 0, "stray");
    check(pg && pg->ncells == 2 && cell_is(pg, &pg->cells[0], "a\n") && cell_is(pg, &pg->cells[1], "b\n") &&
          !strcmp(pg->text, "top\n\nlost bold\ntail stray\na\nb\nz") && pg->nlinks == 1 &&
          has_text(pg, pg->links[0].start, pg->links[0].end, "stray"),
          "layout: stray text inside <table>/<tr> goes before the table, links follow it");
    pf_page_free(pg);
    pg = lay_checked("<table><tr><td>a<table><tr><td>b</table></table>c", 0, "unclosed");
    check(pg && pg->ntables == 2 && pg->tables[1].parent_cell == 0 && !strcmp(pg->text, "a\nb\nc"),
          "layout: unclosed tags close like a browser's");
    pf_page_free(pg);
    pg = lay_checked("<table><tr><td><font color=red><center>a</td><td>b</font></center></td></table>c", 0, "scope");
    check(pg && pg->ncells == 2 && cell_is(pg, &pg->cells[1], "b\n") && pg->nfonts == 1 && pg->naligns == 1 &&
          has_text(pg, pg->fonts[0].start, pg->fonts[0].end, "a"), "layout: end tags do not reach out of a cell");
    pf_page_free(pg);
    pg = lay_checked("<table><tr><td>1<td>2</table><table><tr><td>3</table>", 0, "twotables");
    check(pg && pg->ntables == 2 && !strcmp(pg->text, "1\n2\n3\n"), "layout: adjacent tables");
    pf_page_free(pg);
    pg = lay_checked("<table></table><table><caption>Cap</caption><tr><td>x</table>", 0, "caption");
    check(pg && pg->ntables == 1 && !strcmp(pg->text, "Cap\nx\n"), "layout: empty table omitted; caption before the table");
    pf_page_free(pg);
    pg = lay_checked("<a href=/o><table><tr><td><a href=/i>in</a></table>tail</a>", 0, "nestlink");
    check(pg && pg->nlinks == 1 && !strcmp(pg->links[0].href, "/i"), "layout: link inside a cell inside a link: no overlap");
    pf_page_free(pg);

    /* <center> / <font> ranges */
    pg = lay_checked("a<center>b<p align=right>c</p><div align=left>d</div><h1 align=center>e</h1></center>"
                     "<center><table><tr><td>t</table>u</center>", 0, "align");
    {
        int ok = pg && pg->naligns == 5 && pg->ntables == 1 && pg->tables[0].align == PF_ALIGN_CENTER;
        if (ok) {
            const PfAlign *A = pg->aligns;
            ok = A[0].align == PF_ALIGN_CENTER && has_text(pg, A[0].start, A[0].end, "b\n\nc\n\nd\n\ne\n") &&
                 A[1].align == PF_ALIGN_RIGHT && has_text(pg, A[1].start, A[1].end, "c\n") &&
                 A[2].align == PF_ALIGN_LEFT && has_text(pg, A[2].start, A[2].end, "d\n") &&
                 A[3].align == PF_ALIGN_CENTER && has_text(pg, A[3].start, A[3].end, "e\n") &&
                 has_text(pg, A[4].start, A[4].end, "u\n");
        }
        check(ok, "layout: <center>, <p/div/h1 align> ranges, outer first, cut around a table");
    }
    pf_page_free(pg);
    pg = lay_checked("<font color=#ff4c4c size=+2>a<font size=1 color=bogus>b</font><big>c</big></font>"
                     "<small>d</small><font face=x>e</font><font size=-9>f</font>", 0, "font");
    {
        int ok = pg && pg->nfonts == 5;
        if (ok) {
            const PfFont *F = pg->fonts;
            ok = F[0].color == 0xff4c4c && F[0].size == 5 && has_text(pg, F[0].start, F[0].end, "abc") &&
                 F[1].color == PF_NO_COLOR && F[1].size == 1 && has_text(pg, F[1].start, F[1].end, "b") &&
                 F[2].size == 6 && has_text(pg, F[2].start, F[2].end, "c") &&
                 F[3].size == 2 && has_text(pg, F[3].start, F[3].end, "d") && F[4].size == 1;
        }
        check(ok, "layout: <font> color/size (+n relative to 3), nesting order, big/small, face-only ignored");
    }
    pf_page_free(pg);
    pg = lay_checked("<font color=red>a<table><tr><td>b</table>c</font>", 0, "fonttable");
    check(pg && pg->nfonts == 2 && has_text(pg, pg->fonts[0].start, pg->fonts[0].end, "a") &&
          has_text(pg, pg->fonts[1].start, pg->fonts[1].end, "c"), "layout: fonts do not carry into tables (Netscape)");
    pf_page_free(pg);
    pg = lay_checked("<table><tr align=right valign=bottom bgcolor=navy><td>a<td align=left bgcolor=red>b</table>", 0, "trdef");
    check(pg && pg->cells[0].align == PF_ALIGN_RIGHT && pg->cells[0].valign == PF_VALIGN_BOTTOM &&
          pg->cells[0].bgcolor == 0x000080 && pg->cells[1].align == PF_ALIGN_LEFT && pg->cells[1].bgcolor == 0xff0000,
          "layout: <tr align/valign/bgcolor> are cell defaults");
    pf_page_free(pg);

    /* caps: fall back to flow text */
    {
        size_t cap = (PF_MAX_CELLS + 10) * 5 + 64, k;
        char *h = (char *)malloc(cap);
        char *w;
        strcpy(h, "<table><tr><td>a</table><table><tr>");
        w = h + strlen(h);
        for (k = 0; k < PF_MAX_CELLS + 5; k++) { memcpy(w, "<td>x", 5); w += 5; }
        strcpy(w, "</table><table><tr><td>b</table>");
        pg = lay_checked(h, strlen(h), "cellcap");
        check(pg && pg->ntables == 2 && pg->ncells == 2 && cell_is(pg, &pg->cells[1], "b\n"),
              "layout: a table past the cell cap is plain flow text, the others stay");
        pf_page_free(pg);
        free(h);
    }
    {
        char *h = (char *)malloc((PF_MAX_TABLES + 10) * 32 + 1);
        int k;
        h[0] = '\0';
        for (k = 0; k < PF_MAX_TABLES + 10; k++) strcat(h, "<table><tr><td>c</table>");
        pg = lay_checked(h, strlen(h), "tablecap");
        check(pg && pg->ntables == PF_MAX_TABLES && pg->ncells == PF_MAX_TABLES, "layout: table cap");
        pf_page_free(pg);
        free(h);
    }
    {   /* deep nesting: deeper tables are flow text inside the innermost tracked cell */
        char *h = (char *)malloc(60 * 22 + 1);
        int k;
        h[0] = '\0';
        for (k = 0; k < 60; k++) strcat(h, "<table><tr><td>d");
        pg = lay_checked(h, strlen(h), "deep");
        check(pg && pg->ntables == 32, "layout: nesting deeper than 32 is flow text");
        pf_page_free(pg);
        free(h);
    }

    /* encoding: not UTF-8 -> Windows-1252 */
    {
        const char *h = "<p>caf\xe9 \x93hi\x94 \x81 <a href=/x>go <img src=a.gif alt=\"\xe9t\xe9\"></a> &#xD800;z</p>";
        pg = lay_checked(h, strlen(h), "latin1");
        check(pg && utf8_ok(pg->text, pg->text_len) &&
              strstr(pg->text, "caf\xc3\xa9 \xe2\x80\x9chi\xe2\x80\x9d \xef\xbf\xbd go " PH " \xef\xbf\xbdz") &&
              pg->nimages == 1 && !memcmp(pg->text + pg->images[0].pos, PH, 3) &&
              !strcmp(pg->images[0].alt, "\xc3\xa9t\xc3\xa9") && pg->nlinks == 1 &&
              has_text(pg, pg->links[0].start, pg->links[0].end, "go " PH),
              "layout: Latin-1/cp1252 page -> valid UTF-8, placeholder and link offsets right");
        pf_page_free(pg);
        pg = pf_render_page(h, strlen(h));
        check(pg && strstr(pg->text, "caf\xe9 \x93hi\x94"), "without the flag: bytes passed through as before");
        pf_page_free(pg);
        pg = lay_checked("<p>\xc3\xa9t\xc3\xa9 <img src=b.gif></p>", 0, "utf8");
        check(pg && !strncmp(pg->text, "\xc3\xa9t\xc3\xa9 " PH, 8), "layout: valid UTF-8 left as is");
        pf_page_free(pg);
    }
    /* forms and spans still work in layout mode */
    pg = lay_checked("<table><tr><td><form action=/s><input name=q placeholder=Find></form><td><b>bold</b></table>", 0, "forms");
    check(pg && pg->nforms == 1 && pg->nlinks == 1 && has_text(pg, pg->links[0].start, pg->links[0].end, "[Find ...]") &&
          pg->nspans >= 1, "layout: forms and spans inside cells");
    pf_page_free(pg);

    /* fuzz: random tag soup, invariants on every page */
    {
        static const char *T[] = {"<table>","</table>","<table border=1 align=center width=50%>","<tr>","</tr>",
            "<td>","</td>","<td colspan=2 rowspan=3 valign=top align=right>","<th>","</th>","<td rowspan=0>",
            "<td colspan=0 rowspan=999999>","<tbody>","</tbody>","<thead>","<tfoot>","<caption>","</caption>",
            "<img src=a.gif>","<img src=b.gif width=1 height=1>","<img src=c.png width=200 alt=\"Cee\">",
            "<a href=x>","<a href=y>","</a>","<br>","<br><br>","<center>","</center>","<p align=center>","</p>",
            "<div align=right>","</div>","<font color=red size=+1>","<font color=#ff4c4c size=-1>","</font>",
            "<big>","</big>","<small>","</small>","<body bgcolor=black text=#f00 background=s.gif>","<b>","</b>",
            "<h1 align=center>","</h1>","<ul><li>","</ul>","<form>","<input name=q>","</form>","<pre>","</pre>",
            "text ","  \n ","&amp;","&#x1F600;","&#xD800;","\xc3\xa9","\xe9","\x93","<!--","-->","<script>","</script>",
            "<","\"","=",">","<nobr>","<td/>","<table/>","<div hidden>","<svg>","</svg>","<select name=s><option>x</select>",
            "<tr align=right bgcolor=navy>","<a href=z><img src=d.gif></a>","<td><table><tr><td>n</table>"};
        char buf[4096];
        int it, bad0 = fails;
        unsigned seed = 4242;
        for (it = 0; it < 40000; it++) {
            size_t n = 0;
            int k, cnt;
            PfPage *f;
            srand(seed++);
            cnt = rand() % 90;
            for (k = 0; k < cnt; k++) {
                const char *t = T[rand() % (int)(sizeof T / sizeof *T)];
                size_t l = strlen(t);
                if (n + l >= sizeof buf) break;
                memcpy(buf + n, t, l);
                n += l;
            }
            f = lay_checked(buf, n, "fuzz");
            pf_page_free(f);
            if (fails > bad0) { printf("        input: [%.*s]\n", (int)n, buf); break; }
        }
        check(fails == bad0, "layout fuzz: 40000 random tag soups keep every invariant");
    }
    printf("  (layout invariants checked on %d pages)\n", ncheck_pages);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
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
    expect_page("<noscript>needs js</noscript>yes", PF_OPT_SCRIPTED, "needs js", 0,
                "<noscript> hidden once scripts ran");
    expect_page("<noscript>needs js</noscript>yes", PF_OPT_SCRIPTED | PF_OPT_LAYOUT, "yes", 1,
                "text after <noscript> still shown (scripted, layout)");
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
    test_layout();
    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
