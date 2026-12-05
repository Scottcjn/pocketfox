/* SPDX-License-Identifier: MIT
 *
 * Tests for pocketfox_dom (the HTML5 document tree).
 *
 * Build and run from the repository root:
 *
 *   ./build_dom.sh test          (optimised build, then tests + benchmark)
 *
 * or with the sanitizers, on a machine that has them:
 *
 *   L=third_party/lexbor/source
 *   cc -std=gnu99 -g -fsanitize=address,undefined -I. -I$L -DLEXBOR_STATIC \
 *      -o test_dom tests/test_dom.c pocketfox_dom.c \
 *      $(find $L/lexbor -name '*.c') -lm && ./test_dom
 *
 *   ./test_dom --bench [megabytes]   timing + memory of one big page
 *                                    (use an optimised build, no ASan)
 *
 * This file uses only pocketfox_dom.h - never a parser header - so it also
 * proves the API is enough to walk and change a tree.
 */
#include "../pocketfox_dom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/resource.h>

static int fails = 0;
static int checks = 0;

#define CHECK(cond, label) do { int ok_ = (cond); checks++; \
    printf(ok_ ? "  PASS: %s\n" : "  FAIL: %s\n", label); \
    if (!ok_) fails++; } while (0)

/* ---- helpers ----------------------------------------------------------- */

typedef struct { char *s; size_t len, cap; } Str;

static void str_add(Str *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->s = (char *) realloc(b->s, b->cap);
        if (b->s == NULL) { perror("realloc"); exit(2); }
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}
static void str_adds(Str *b, const char *s) { str_add(b, s, strlen(s)); }

/*
 * The shape of a subtree as one line, built only with the public walking
 * API:  element -> tag(child,child)   text -> 'text'   comment -> <!--x-->
 */
static void shape_into(Str *b, PfNode *n) {
    PfNode *c;
    size_t len;
    const char *d;
    int first = 1;

    switch (pf_node_type(n)) {
        case PF_NODE_ELEMENT:
            str_adds(b, pf_node_tag(n));
            break;
        case PF_NODE_TEXT:
            d = pf_node_data(n, &len);
            str_adds(b, "'"); str_add(b, d, len); str_adds(b, "'");
            return;
        case PF_NODE_COMMENT:
            d = pf_node_data(n, &len);
            str_adds(b, "<!--"); str_add(b, d, len); str_adds(b, "-->");
            return;
        case PF_NODE_DOCUMENT: str_adds(b, "#document"); break;
        case PF_NODE_DOCTYPE:  str_adds(b, "#doctype"); return;
        case PF_NODE_FRAGMENT: str_adds(b, "#fragment"); break;
        default:               str_adds(b, "#other"); return;
    }

    if (pf_node_first_child(n) == NULL) return;

    str_adds(b, "(");
    for (c = pf_node_first_child(n); c != NULL; c = pf_node_next_sibling(c)) {
        if (!first) str_adds(b, ",");
        first = 0;
        if (pf_node_parent(c) != n) str_adds(b, "!BADPARENT!");
        shape_into(b, c);
    }
    str_adds(b, ")");
}

static char *shape(PfNode *n) {
    Str b = { NULL, 0, 0 };
    str_adds(&b, "");
    if (n != NULL) shape_into(&b, n);
    return b.s;
}

static int check_shape(PfNode *n, const char *want, const char *label) {
    char *got = shape(n);
    int ok = strcmp(got, want) == 0;
    CHECK(ok, label);
    if (!ok) printf("        want: %s\n        got:  %s\n", want, got);
    free(got);
    return ok;
}

/* Parse a page and compare the shape of <body>. */
static void body_shape(const char *html, const char *want, const char *label) {
    PfDoc *d = pf_dom_parse(html, strlen(html), NULL);
    if (d == NULL) { CHECK(0, label); return; }
    check_shape(pf_dom_body(d), want, label);
    pf_dom_free(d);
}

static int check_str(const char *got, const char *want, const char *label) {
    int ok = got != NULL && strcmp(got, want) == 0;
    CHECK(ok, label);
    if (!ok) printf("        want: %s\n        got:  %s\n", want, got ? got : "(null)");
    return ok;
}

/* inner HTML of a node equals want */
static void check_inner(PfNode *n, const char *want, const char *label) {
    char *s = pf_node_inner_html(n, NULL);
    check_str(s, want, label);
    pf_free(s);
}

static void check_text(PfNode *n, const char *want, const char *label) {
    char *s = pf_node_text_content(n, NULL);
    check_str(s, want, label);
    pf_free(s);
}

/* Independent strict UTF-8 check (not the one inside pocketfox_dom.c). */
static int utf8_ok(const char *s, size_t n) {
    const unsigned char *p = (const unsigned char *) s;
    size_t i = 0;
    while (i < n) {
        unsigned long cp; int k, j;
        if (p[i] < 0x80) { i++; continue; }
        if ((p[i] & 0xE0) == 0xC0) { k = 1; cp = p[i] & 0x1F; }
        else if ((p[i] & 0xF0) == 0xE0) { k = 2; cp = p[i] & 0x0F; }
        else if ((p[i] & 0xF8) == 0xF0) { k = 3; cp = p[i] & 0x07; }
        else return 0;
        if (i + (size_t) k >= n + 0 && i + (size_t) k > n - 1) return 0;
        for (j = 1; j <= k; j++) {
            if ((p[i + j] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (p[i + j] & 0x3F);
        }
        if (k == 1 && cp < 0x80) return 0;
        if (k == 2 && cp < 0x800) return 0;
        if (k == 3 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
        if (cp >= 0xD800 && cp <= 0xDFFF) return 0;
        i += (size_t) k + 1;
    }
    return 1;
}

/* Whole document serializes to valid UTF-8. */
static int doc_utf8_ok(PfDoc *d) {
    size_t n = 0;
    char *s = pf_node_outer_html(pf_dom_document(d), &n);
    int ok = s != NULL && utf8_ok(s, n);
    pf_free(s);
    return ok;
}

static size_t count_tag(PfNode *root, const char *tag) {
    PfNodeList *l = pf_node_get_elements_by_tag(root, tag);
    size_t n = l ? l->count : (size_t) -1;
    pf_nodelist_free(l);
    return n;
}

static PfNode *qs(PfNode *root, const char *sel) {
    PfNode *out = NULL;
    if (pf_node_query_selector(root, sel, &out) != PF_DOM_OK) return NULL;
    return out;
}

static size_t qsa_count(PfNode *root, const char *sel) {
    PfNodeList *l = NULL;
    size_t n;
    if (pf_node_query_selector_all(root, sel, &l) != PF_DOM_OK) return (size_t) -1;
    n = l->count;
    pf_nodelist_free(l);
    return n;
}

static double now_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double) tv.tv_sec * 1000.0 + (double) tv.tv_usec / 1000.0;
}

/* Peak resident memory of this process, in KB. */
static long peak_kb(void) {
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return -1;
#ifdef __APPLE__
    return (long) (ru.ru_maxrss / 1024);    /* bytes on Mac OS X */
#else
    return (long) ru.ru_maxrss;             /* kilobytes on Linux */
#endif
}

/* A 1996-style product table: no closing tags on cells or rows, <font>
 * everywhere, entities. Returns malloc'd HTML of at least `target` bytes. */
static char *make_big_page(size_t target, size_t *out_len, size_t *out_rows) {
    Str b = { NULL, 0, 0 };
    char row[512];
    size_t rows = 0;

    str_adds(&b, "<html><head><title>Big catalog</title></head>\n"
                 "<body bgcolor=#ffffff text=#000000><center>"
                 "<h1>Catalog</h1><table border=1 cellpadding=2 width=100%>\n");
    while (b.len < target) {
        int n = sprintf(row,
            "<tr bgcolor=%s><td><font face=arial size=2><a href=\"/item/%lu.html\">"
            "Item %lu</a></font><td><font size=2>Description of item %lu &amp; "
            "its <b>bold <i>claims</b></i> &copy; 1996<td align=right id=p%lu>"
            "$%lu.95\n",
            (rows & 1) ? "#eeeeee" : "#ffffff", (unsigned long) rows,
            (unsigned long) rows, (unsigned long) rows, (unsigned long) rows,
            (unsigned long) (rows % 500));
        str_add(&b, row, (size_t) n);
        rows++;
    }
    str_adds(&b, "</table></center></body></html>\n");
    *out_len = b.len;
    *out_rows = rows;
    return b.s;
}

/* ---- tests ------------------------------------------------------------- */

static void test_implied(void) {
    PfDoc *d;
    PfNode *doc, *root;

    printf("implied html/head/body\n");

    d = pf_dom_parse("hello", 5, NULL);
    CHECK(d != NULL, "bare text parses");
    doc = pf_dom_document(d);
    root = pf_dom_root(d);
    CHECK(pf_node_type(doc) == PF_NODE_DOCUMENT, "document node type");
    CHECK(pf_node_parent(doc) == NULL, "document has no parent");
    CHECK(pf_node_tag(doc) == NULL, "document has no tag");
    CHECK(pf_node_is(root, "html"), "root is <html>");
    CHECK(pf_node_parent(root) == doc, "root's parent is the document");
    check_shape(doc, "#document(html(head,body('hello')))", "html, head, body are made up");
    CHECK(pf_node_is(pf_dom_head(d), "head") && pf_node_is(pf_dom_body(d), "body"), "head and body accessors");
    CHECK(pf_node_doc(pf_dom_body(d)) == d && pf_node_doc(doc) == d, "node -> its PfDoc");
    CHECK(pf_node_last_child(root) == pf_dom_body(d), "last_child");
    CHECK(pf_node_prev_sibling(pf_dom_body(d)) == pf_dom_head(d), "prev_sibling");
    pf_dom_free(d);

    d = pf_dom_parse("", 0, NULL);
    CHECK(d != NULL, "empty input parses");
    check_shape(pf_dom_document(d), "#document(html(head,body))", "empty input still gets html/head/body");
    pf_dom_free(d);

    d = pf_dom_parse(NULL, 0, NULL);
    CHECK(d != NULL && pf_dom_body(d) != NULL, "NULL input is treated as empty");
    pf_dom_free(d);

    d = pf_dom_parse("<!DOCTYPE html><title>T</title><p>x", 35, NULL);
    check_shape(pf_dom_document(d), "#document(#doctype,html(head(title('T')),body(p('x'))))",
                "doctype + title goes to head, p to body");
    pf_dom_free(d);

    d = pf_dom_parse("<frameset><frame src=a></frameset>", 34, NULL);
    CHECK(pf_dom_body(d) == NULL, "frameset page has no body");
    check_shape(pf_dom_root(d), "html(head,frameset(frame))", "frameset tree");
    pf_dom_free(d);

    body_shape("<p>one<p>two<ul><li>a<li>b</ul>", "body(p('one'),p('two'),ul(li('a'),li('b')))",
               "unclosed <p> and <li>");
    body_shape("<dl><dt>a<dd>b<dt>c</dl><br><hr><img src=x>after",
               "body(dl(dt('a'),dd('b'),dt('c')),br,hr,img,'after')", "dt/dd and void elements");
}

static void test_tables_1996(void) {
    printf("1996 table pages\n");

    body_shape("<table><tr><td>a<td>b<tr><td>c</table>",
               "body(table(tbody(tr(td('a'),td('b')),tr(td('c')))))",
               "unclosed td/tr, implied tbody");

    body_shape("<body bgcolor=#ffffff><center><table border=1 width=100%>"
               "<tr><td><font size=2>one<td>two<tr><th>three</table></center>",
               "body(center(table(tbody(tr(td(font('one')),td('two')),tr(th('three'))))))",
               "center + table + font inside a cell left open");

    body_shape("<table><td>x</table>", "body(table(tbody(tr(td('x')))))",
               "td straight inside table: tbody and tr implied");

    body_shape("<font face=arial><table><tr><td>text</table></font>after",
               "body(font(table(tbody(tr(td('text'))))),'after')",
               "font wrapping a whole table");

    body_shape("<table><font color=red><tr><td>x</td></tr></font></table>",
               "body(font,table(tbody(tr(td('x')))))",
               "font between table and tr is fostered out in front");

    body_shape("<table><tr><td>a</td>stray<td>b</td></tr></table>",
               "body('stray',table(tbody(tr(td('a'),td('b')))))",
               "text between cells is foster-parented before the table");

    body_shape("<table><tr><td><table><tr><td>in</table>out<td>z</table>",
               "body(table(tbody(tr(td(table(tbody(tr(td('in')))),'out'),td('z')))))",
               "nested table inside an unclosed cell");

    body_shape("<table><caption>cap<thead><tr><th>h<tfoot><tr><td>f<tbody><tr><td>b</table>",
               "body(table(caption('cap'),thead(tr(th('h'))),tfoot(tr(td('f'))),tbody(tr(td('b')))))",
               "caption/thead/tfoot/tbody all unclosed");

    body_shape("<table><colgroup><col><col><tr><td>a</table>",
               "body(table(colgroup(col,col),tbody(tr(td('a')))))", "colgroup closes itself");

    body_shape("<center><font size=+1><b>Welcome</b></font><br><a href=x><img src=y border=0></a></center>",
               "body(center(font(b('Welcome')),br,a(img)))", "center/font/b/a/img");

    body_shape("<select><option>a<option>b</select>", "body(select(option('a'),option('b')))",
               "unclosed option");
}

static void test_misnested(void) {
    printf("misnested formatting (adoption agency)\n");

    body_shape("<b><i>x</b>y</i>", "body(b(i('x')),i('y'))", "<b><i>x</b>y</i>");
    body_shape("<b>1<p>2</b>3</p>", "body(b('1'),p(b('2'),'3'))", "<b>1<p>2</b>3</p>");
    body_shape("<a href=1>one<a href=2>two", "body(a('one'),a('two'))", "a inside a closes the first");
    body_shape("<p><b>bold<p>still bold", "body(p(b('bold')),p(b('still bold')))",
               "formatting reopened in the next paragraph");
    body_shape("<i><b>x</i>y</b>z", "body(i(b('x')),b('y'),'z')", "<i><b>x</i>y</b>z");
    body_shape("</b></td>text</table>", "body('text')", "stray end tags are dropped");
    body_shape("<h1>a<h2>b", "body(h1('a'),h2('b'))", "heading closes heading");
}

static void test_rawtext_comments(void) {
    PfDoc *d;
    PfNode *s, *st, *t;
    const char *page =
        "<head><script>if (a<b && c>d) document.write(\"<b>hi</b>\"); // </p>\n</script>"
        "<style>p > a { color: red } /* <i> */</style></head>"
        "<body><!-- hi --><p>x<!--in--></p><textarea><b>&amp;</b></textarea>"
        "<!-->gone<!---><!--a--b-->";
    const char *want_script = "if (a<b && c>d) document.write(\"<b>hi</b>\"); // </p>\n";

    printf("script/style raw text, comments\n");

    d = pf_dom_parse(page, strlen(page), NULL);
    s = qs(pf_dom_document(d), "script");
    st = qs(pf_dom_document(d), "style");
    CHECK(s != NULL && st != NULL, "script and style found in head");
    t = pf_node_first_child(s);
    CHECK(t != NULL && pf_node_type(t) == PF_NODE_TEXT && pf_node_next_sibling(t) == NULL,
          "script has exactly one text child");
    check_str(pf_node_data(t, NULL), want_script, "script text is untouched (no tags, no entities)");
    check_text(st, "p > a { color: red } /* <i> */", "style text is untouched");
    CHECK(count_tag(pf_dom_document(d), "b") == 0 && count_tag(pf_dom_document(d), "i") == 0,
          "no <b>/<i> elements were made from script/style/textarea text");
    check_shape(pf_dom_body(d), "body(<!-- hi -->,p('x',<!--in-->),textarea('<b>&</b>'),<!---->,'gone',<!---->,<!--a--b-->)",
                "comments are nodes; textarea is text with entities decoded");
    check_inner(s, want_script, "script serializes without escaping");
    pf_dom_free(d);

    d = pf_dom_parse("<script>a</script><noscript><p>no js</p></noscript>", 51, NULL);
    check_shape(pf_dom_root(d), "html(head(script('a'),noscript),body(p('no js')))",
                "scripting off: noscript in head ends at <p>, which moves to body");
    pf_dom_free(d);
    d = pf_dom_parse("<body><noscript><p>no js</p></noscript>", 39, NULL);
    check_shape(pf_dom_body(d), "body(noscript(p('no js')))", "scripting off: noscript content is parsed");
    pf_dom_free(d);
    d = pf_dom_parse_ex("<body><noscript><p>no js</p></noscript>", 39, NULL, PF_DOM_PARSE_SCRIPTING);
    check_shape(pf_dom_body(d), "body(noscript('<p>no js</p>'))", "scripting on: noscript content is text");
    pf_dom_free(d);
}

static void test_entities_encoding(void) {
    PfDoc *d;
    PfNode *p;
    const char *e = "<p title=\"a&amp;b&quot;c&nbsp;\">&nbsp;&amp;&lt;&gt;&#65;&#x42;&copy;&#150;&eacute;&bogus;&amp</p>";
    static const char cp1252[] = "<p>caf\xe9 \x93quoted\x94 \x80" "5 na\xefve \x99</p>";
    static const char cp1252_meta[] =
        "<html><head><meta http-equiv=\"Content-Type\" content=\"text/html; charset=iso-8859-1\">"
        "<title>\xa9 1996</title></head><body>\xc3\xa9</body></html>";
    static const char utf8_meta[] = "<meta charset=utf-8><p>caf\xc3\xa9 \xe2\x82\xac</p>";
    static const char bad_utf8[] = "<p>ok \xff\xc3 \xe2\x82 \xed\xa0\x80 \xc0\xaf end</p>";
    static const char bom[] = "\xef\xbb\xbf<p>bom \xc3\xa9</p>";
    static const char u16le[] = { '\xff', '\xfe', '<', 0, 'p', 0, '>', 0, '\xe9', 0, '\xac', '\x20',
                                  '\x3d', '\xd8', '\x00', '\xde', '<', 0, '/', 0, 'p', 0, '>', 0 };
    static const char u16be[] = { '\xfe', '\xff', 0, '<', 0, 'p', 0, '>', 0, '\xe9', 0, '<', 0, '/', 0, 'p', 0, '>' };
    static const char sjis[] = "<meta charset=Shift_JIS><p>\x93\xfa\x96\x7b</p>";

    printf("entities and character encodings\n");

    d = pf_dom_parse(e, strlen(e), NULL);
    p = qs(pf_dom_document(d), "p");
    check_text(p, "\xc2\xa0&<>AB\xc2\xa9\xe2\x80\x93\xc3\xa9&bogus;&",
               "&nbsp; &amp; &lt; &gt; &#65; &#x42; &copy; &#150;(cp1252 remap) &eacute; unknown kept");
    check_str(pf_attr_get(p, "title", NULL), "a&b\"c\xc2\xa0", "entities in attribute values");
    check_inner(pf_dom_body(d), "<p title=\"a&amp;b&quot;c&nbsp;\">&nbsp;&amp;&lt;&gt;AB\xc2\xa9\xe2\x80\x93\xc3\xa9&amp;bogus;&amp;</p>",
                "serializer escapes & < > nbsp and quotes again");
    CHECK(strcmp(pf_dom_charset(d), "utf-8") == 0, "plain ASCII page reports utf-8");
    pf_dom_free(d);

    d = pf_dom_parse(cp1252, sizeof(cp1252) - 1, NULL);
    CHECK(strcmp(pf_dom_charset(d), "windows-1252") == 0, "no label + invalid UTF-8 -> windows-1252 guess");
    check_text(pf_dom_body(d), "caf\xc3\xa9 \xe2\x80\x9cquoted\xe2\x80\x9d \xe2\x82\xac" "5 na\xc3\xafve \xe2\x84\xa2",
               "cp1252 bytes: e-acute, curly quotes, euro, i-diaeresis, trademark");
    CHECK(doc_utf8_ok(d), "tree is valid UTF-8 (cp1252 guess)");
    pf_dom_free(d);

    d = pf_dom_parse(cp1252, sizeof(cp1252) - 1, "ISO-8859-1");
    CHECK(strcmp(pf_dom_charset(d), "windows-1252") == 0, "hint ISO-8859-1 is decoded as windows-1252");
    check_text(pf_dom_body(d), "caf\xc3\xa9 \xe2\x80\x9cquoted\xe2\x80\x9d \xe2\x82\xac" "5 na\xc3\xafve \xe2\x84\xa2",
               "same text with the hint");
    pf_dom_free(d);

    d = pf_dom_parse(cp1252_meta, sizeof(cp1252_meta) - 1, NULL);
    CHECK(strcmp(pf_dom_charset(d), "windows-1252") == 0, "<meta http-equiv ... charset=iso-8859-1> is honoured");
    check_text(qs(pf_dom_document(d), "title"), "\xc2\xa9 1996", "title decoded from latin-1");
    check_text(pf_dom_body(d), "\xc3\x83\xc2\xa9", "bytes C3 A9 under a latin-1 label stay two characters");
    CHECK(doc_utf8_ok(d), "tree is valid UTF-8 (meta latin-1)");
    pf_dom_free(d);

    d = pf_dom_parse(cp1252_meta, sizeof(cp1252_meta) - 1, "utf-8");
    CHECK(strcmp(pf_dom_charset(d), "utf-8") == 0, "HTTP hint beats <meta>");
    check_text(pf_dom_body(d), "\xc3\xa9", "body read as UTF-8 under the hint");
    check_text(qs(pf_dom_document(d), "title"), "\xef\xbf\xbd 1996", "lone A9 byte under UTF-8 becomes U+FFFD");
    pf_dom_free(d);

    d = pf_dom_parse(utf8_meta, sizeof(utf8_meta) - 1, NULL);
    CHECK(strcmp(pf_dom_charset(d), "utf-8") == 0, "<meta charset=utf-8>");
    check_text(pf_dom_body(d), "caf\xc3\xa9 \xe2\x82\xac", "UTF-8 text passes through unchanged");
    pf_dom_free(d);

    d = pf_dom_parse(bad_utf8, sizeof(bad_utf8) - 1, "UTF-8");
    check_text(pf_dom_body(d),
               /* WHATWG maximal subparts: FF|C3 two, E2 82 one, ED A0 80 three, C0|AF two */
               "ok \xef\xbf\xbd\xef\xbf\xbd \xef\xbf\xbd \xef\xbf\xbd\xef\xbf\xbd\xef\xbf\xbd \xef\xbf\xbd\xef\xbf\xbd end",
               "invalid, truncated, surrogate and overlong UTF-8 all become U+FFFD");
    CHECK(doc_utf8_ok(d), "tree is valid UTF-8 (broken UTF-8 input)");
    pf_dom_free(d);

    d = pf_dom_parse(bom, sizeof(bom) - 1, "windows-1252");
    CHECK(strcmp(pf_dom_charset(d), "utf-8") == 0, "UTF-8 BOM beats the hint");
    check_shape(pf_dom_body(d), "body(p('bom \xc3\xa9'))", "BOM is stripped, not put in the tree");
    pf_dom_free(d);

    d = pf_dom_parse(u16le, sizeof(u16le), NULL);
    CHECK(strcmp(pf_dom_charset(d), "utf-16le") == 0, "UTF-16LE BOM");
    check_shape(pf_dom_body(d), "body(p('\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80'))", "UTF-16LE incl. a surrogate pair");
    pf_dom_free(d);

    d = pf_dom_parse(u16be, sizeof(u16be), NULL);
    CHECK(strcmp(pf_dom_charset(d), "utf-16be") == 0, "UTF-16BE BOM");
    check_shape(pf_dom_body(d), "body(p('\xc3\xa9'))", "UTF-16BE text");
    pf_dom_free(d);

    d = pf_dom_parse(sjis, sizeof(sjis) - 1, NULL);
    CHECK(pf_dom_charset_unsupported(d) == 1, "Shift_JIS is reported as unsupported");
    CHECK(doc_utf8_ok(d), "tree is still valid UTF-8 for an unsupported charset");
    pf_dom_free(d);

    d = pf_dom_parse("<p>a\0b</p>", 10, NULL);
    CHECK(doc_utf8_ok(d) && pf_dom_body(d) != NULL, "NUL byte in text does not break the parse");
    pf_dom_free(d);
}

static void test_lookup_attrs(void) {
    PfDoc *d;
    PfNode *a, *n, *doc;
    PfAttr *at;
    PfNodeList *l;
    size_t len = 99;
    Str names = { NULL, 0, 0 };
    const char *page =
        "<div id=main class='box wide'><A HREF=\"x.html?a=1&amp;b=2\" Target=_blank disabled ID=link1>go</A>"
        "<table id=t><tr><td id=c1>1<td id=c2>2<tr><TD id=c3>3</table><p id=dup>first<p id=dup>second</div>";

    printf("getElementById, tag lists, attributes\n");

    d = pf_dom_parse(page, strlen(page), NULL);
    doc = pf_dom_document(d);

    CHECK(pf_node_is(pf_dom_get_element_by_id(d, "main"), "div"), "getElementById(main)");
    CHECK(pf_node_is(pf_dom_get_element_by_id(d, "c3"), "td"), "getElementById(c3)");
    CHECK(pf_dom_get_element_by_id(d, "nope") == NULL, "missing id -> NULL");
    CHECK(pf_dom_get_element_by_id(d, "MAIN") == NULL, "ids are case-sensitive");
    CHECK(pf_dom_get_element_by_id(d, "") == NULL, "empty id -> NULL");
    check_text(pf_dom_get_element_by_id(d, "dup"), "first", "duplicate id: first in document order");

    CHECK(count_tag(doc, "td") == 3, "3 td elements");
    CHECK(count_tag(doc, "TD") == 3, "tag match is case-insensitive");
    CHECK(count_tag(doc, "tr") == 2 && count_tag(doc, "tbody") == 1, "2 tr, 1 implied tbody");
    CHECK(count_tag(doc, "blink") == 0, "no matches -> empty list");
    CHECK(count_tag(doc, "*") == 14, "* lists every element");
    CHECK(count_tag(pf_dom_get_element_by_id(d, "t"), "*") == 6, "list is limited to the subtree, root not included");
    l = pf_node_get_elements_by_tag(doc, "td");
    CHECK(l != NULL && l->count == 3 && strcmp(pf_attr_get(l->items[0], "id", NULL), "c1") == 0
          && strcmp(pf_attr_get(l->items[2], "id", NULL), "c3") == 0, "tag list is in document order");
    pf_nodelist_free(l);

    a = pf_dom_get_element_by_id(d, "link1");
    CHECK(pf_node_is(a, "a"), "uppercase <A ID=...> found; tag is lowercase");
    check_str(pf_attr_get(a, "href", &len), "x.html?a=1&b=2", "href value, entity decoded");
    CHECK(len == 14, "attribute length reported");
    check_str(pf_attr_get(a, "HREF", NULL), "x.html?a=1&b=2", "attribute lookup is case-insensitive");
    check_str(pf_attr_get(a, "target", NULL), "_blank", "unquoted attribute value");
    check_str(pf_attr_get(a, "disabled", &len), "", "attribute with no value is \"\"");
    CHECK(len == 0 && pf_attr_has(a, "disabled"), "valueless attribute exists");
    CHECK(pf_attr_get(a, "nope", NULL) == NULL && !pf_attr_has(a, "nope"), "missing attribute -> NULL");

    for (at = pf_attr_first(a); at != NULL; at = pf_attr_next(at)) {
        str_adds(&names, pf_attr_name(at, NULL)); str_adds(&names, "=");
        str_adds(&names, pf_attr_value(at, NULL)); str_adds(&names, ";");
    }
    check_str(names.s, "href=x.html?a=1&b=2;target=_blank;disabled=;id=link1;", "iterate in source order, names lowercase");
    free(names.s);

    CHECK(pf_attr_set(a, "title", "say \"hi\" <&>", 12) == PF_DOM_OK, "set a new attribute");
    check_str(pf_attr_get(a, "title", NULL), "say \"hi\" <&>", "read it back");
    CHECK(pf_attr_set(a, "HREF", "y.html", 6) == PF_DOM_OK, "overwrite via uppercase name");
    check_str(pf_attr_get(a, "href", NULL), "y.html", "overwritten value");
    CHECK(pf_attr_set(a, "data-x", NULL, 0) == PF_DOM_OK && pf_attr_has(a, "data-x"), "set with NULL value");
    CHECK(pf_attr_set(a, "data-bad", "a\xff" "b", 3) == PF_DOM_OK, "set a value with an invalid byte");
    check_str(pf_attr_get(a, "data-bad", NULL), "a\xef\xbf\xbd" "b", "invalid byte stored as U+FFFD");
    CHECK(pf_attr_remove(a, "data-bad") == PF_DOM_OK && pf_attr_remove(a, "target") == PF_DOM_OK
          && pf_attr_remove(a, "disabled") == PF_DOM_OK && pf_attr_remove(a, "data-x") == PF_DOM_OK, "remove attributes");
    CHECK(!pf_attr_has(a, "target"), "removed attribute is gone");
    CHECK(pf_attr_remove(a, "target") == PF_DOM_OK, "removing a missing attribute is ok");
    n = pf_node_parent(a);
    {
        char *s = pf_node_outer_html(a, NULL);
        check_str(s, "<a href=\"y.html\" id=\"link1\" title=\"say &quot;hi&quot; &lt;&amp;&gt;\">go</a>",
                  "attribute round trip through the serializer (< > & \" escaped, as the current HTML standard says)");
        pf_free(s);
    }

    /* id index follows attribute changes */
    CHECK(pf_attr_set(a, "id", "renamed", 7) == PF_DOM_OK, "change id");
    CHECK(pf_dom_get_element_by_id(d, "link1") == NULL && pf_dom_get_element_by_id(d, "renamed") == a,
          "getElementById follows an id change");
    CHECK(pf_attr_remove(a, "id") == PF_DOM_OK && pf_dom_get_element_by_id(d, "renamed") == NULL,
          "getElementById after id removal");
    CHECK(pf_attr_set(n, "id", "fresh", 5) == PF_DOM_OK && pf_dom_get_element_by_id(d, "fresh") == n
          && pf_dom_get_element_by_id(d, "main") == NULL, "id replaced on another element");
    check_str(pf_attr_get(n, "class", NULL), "box wide", "single-quoted class value");

    /* wrong node types fail softly */
    n = pf_node_first_child(a);
    CHECK(pf_node_type(n) == PF_NODE_TEXT, "a's child is text");
    CHECK(pf_attr_get(n, "x", NULL) == NULL && pf_attr_first(n) == NULL, "attribute read on a text node -> NULL");
    CHECK(pf_attr_set(n, "x", "y", 1) == PF_DOM_ERR_TYPE && pf_attr_remove(n, "x") == PF_DOM_ERR_TYPE,
          "attribute write on a text node -> type error");
    CHECK(pf_attr_set(a, "", "y", 1) == PF_DOM_ERR_ARG, "empty attribute name refused");
    CHECK(pf_attr_set(a, "a b", "y", 1) == PF_DOM_ERR_ARG && pf_attr_set(a, "x>", "y", 1) == PF_DOM_ERR_ARG
          && pf_attr_set(a, "on=click", "y", 1) == PF_DOM_ERR_ARG && pf_attr_set(a, "\xff", "y", 1) == PF_DOM_ERR_ARG,
          "attribute names that would break the HTML are refused");
    CHECK(pf_attr_set(a, "data-\xc3\xa9:x_1.y", "ok", 2) == PF_DOM_OK, "unusual but legal attribute name accepted");

    pf_dom_free(d);
}

static void test_mutation(void) {
    PfDoc *d, *d2;
    PfNode *body, *ul, *li, *a, *b, *c, *t, *frag, *copy, *x;
    int wrapper1 = 1, wrapper2 = 2;

    printf("create / append / insertBefore / remove\n");

    d = pf_dom_parse("<ul id=l><li>a<li>c</ul>", 24, NULL);
    body = pf_dom_body(d);
    ul = pf_dom_get_element_by_id(d, "l");
    a = pf_node_first_child(ul);
    c = pf_node_last_child(ul);

    li = pf_dom_create_element(d, "LI");
    CHECK(li != NULL && pf_node_is(li, "li"), "create element; name is lowercased");
    CHECK(pf_node_parent(li) == NULL && pf_node_doc(li) == d, "new element is detached but owned by the doc");
    CHECK(pf_node_user(li) == NULL, "user slot starts NULL");
    CHECK(pf_dom_create_element(d, "") == NULL && pf_dom_create_element(d, "a b") == NULL && pf_dom_create_element(d, "1x") == NULL
          && pf_dom_create_element(d, "x><script") == NULL, "bad element names are refused");
    CHECK(pf_node_is(pf_dom_create_element(d, "my-widget"), "my-widget"), "custom element name accepted");
    t = pf_dom_create_text(d, "b <&> \xff", 7);
    CHECK(t != NULL && pf_node_type(t) == PF_NODE_TEXT, "create text");
    CHECK(pf_node_append_child(li, t) == PF_DOM_OK, "append text to the new element");
    CHECK(pf_node_insert_before(ul, li, c) == PF_DOM_OK, "insertBefore");
    check_inner(ul, "<li>a</li><li>b &lt;&amp;&gt; \xef\xbf\xbd</li><li>c</li>", "inserted in the middle; text escaped; bad byte -> U+FFFD");

    b = li;
    CHECK(pf_node_append_child(ul, a) == PF_DOM_OK, "appendChild of a node already in the tree moves it");
    check_shape(ul, "ul(li('b <&> \xef\xbf\xbd'),li('c'),li('a'))", "moved to the end");
    CHECK(pf_node_insert_before(ul, a, b) == PF_DOM_OK, "move back to the front");
    CHECK(pf_node_first_child(ul) == a && pf_node_next_sibling(a) == b && pf_node_prev_sibling(b) == a, "sibling links after the move");
    CHECK(pf_node_insert_before(ul, b, b) == PF_DOM_OK, "insertBefore(x, x) is a no-op");
    CHECK(pf_node_insert_before(ul, b, NULL) == PF_DOM_OK && pf_node_last_child(ul) == b, "insertBefore(x, NULL) appends");
    CHECK(pf_node_insert_before(ul, b, c) == PF_DOM_OK, "and back before c");

    CHECK(pf_node_append_child(a, ul) == PF_DOM_ERR_HIERARCHY, "appending an ancestor into its descendant is refused");
    CHECK(pf_node_append_child(ul, ul) == PF_DOM_ERR_HIERARCHY, "appending a node to itself is refused");
    CHECK(pf_node_insert_before(ul, pf_dom_create_element(d, "li"), body) == PF_DOM_ERR_NOT_FOUND, "ref that is not a child is refused");
    CHECK(pf_node_append_child(t, pf_dom_create_element(d, "b")) == PF_DOM_ERR_HIERARCHY, "text nodes cannot have children");
    CHECK(pf_node_append_child(pf_dom_document(d), pf_dom_create_element(d, "html")) == PF_DOM_ERR_HIERARCHY,
          "a second root element is refused");
    CHECK(pf_node_append_child(NULL, a) == PF_DOM_ERR_ARG && pf_node_append_child(ul, NULL) == PF_DOM_ERR_ARG, "NULL arguments");
    check_shape(ul, "ul(li('a'),li('b <&> \xef\xbf\xbd'),li('c'))", "tree unchanged by the refused calls");

    pf_node_set_user(b, &wrapper1);
    pf_node_set_user(t, &wrapper2);
    CHECK(pf_node_remove_child(ul, b) == PF_DOM_OK, "removeChild");
    CHECK(pf_node_parent(b) == NULL && pf_node_next_sibling(b) == NULL && pf_node_prev_sibling(b) == NULL, "removed node is fully unlinked");
    CHECK(pf_node_first_child(b) == t, "removed node keeps its subtree");
    CHECK(pf_node_user(b) == &wrapper1 && pf_node_user(t) == &wrapper2, "user slots survive removal");
    check_shape(ul, "ul(li('a'),li('c'))", "list after removal");
    CHECK(pf_node_remove_child(ul, b) == PF_DOM_ERR_NOT_FOUND, "removeChild of a non-child -> not found");
    CHECK(pf_node_append_child(ul, b) == PF_DOM_OK && pf_node_user(b) == &wrapper1, "re-append the removed node; user slot intact");

    copy = pf_node_clone(ul, 1);
    CHECK(copy != NULL && pf_node_parent(copy) == NULL, "deep clone is detached");
    check_shape(copy, "ul(li('a'),li('c'),li('b <&> \xef\xbf\xbd'))", "deep clone has the same shape");
    check_str(pf_attr_get(copy, "id", NULL), "l", "clone keeps attributes");
    CHECK(pf_node_user(pf_node_last_child(copy)) == NULL && pf_node_user(pf_node_first_child(pf_node_last_child(copy))) == NULL,
          "clone does not copy user slots");
    CHECK(pf_node_user(b) == &wrapper1, "original keeps its user slot");
    x = pf_node_clone(ul, 0);
    check_shape(x, "ul", "shallow clone has no children");
    pf_node_destroy(x);
    pf_node_destroy(copy);

    frag = pf_dom_create_fragment(d);
    CHECK(pf_node_type(frag) == PF_NODE_FRAGMENT, "create fragment");
    CHECK(pf_node_append_child(frag, pf_dom_create_element(d, "hr")) == PF_DOM_OK
          && pf_node_append_child(frag, pf_dom_create_comment(d, "note", 4)) == PF_DOM_OK
          && pf_node_append_child(frag, pf_dom_create_text(d, "tail", 4)) == PF_DOM_OK, "fill the fragment");
    CHECK(pf_node_insert_before(body, frag, ul) == PF_DOM_OK, "insert the fragment");
    check_shape(body, "body(hr,<!--note-->,'tail',ul(li('a'),li('c'),li('b <&> \xef\xbf\xbd')))", "fragment children moved in, in order");
    CHECK(pf_node_first_child(frag) == NULL && pf_node_parent(frag) == NULL, "fragment is left empty and detached");

    pf_node_remove(ul);
    CHECK(pf_node_parent(ul) == NULL && pf_dom_get_element_by_id(d, "l") == NULL, "remove(): detached subtree is not found by id");
    pf_node_remove(ul);
    CHECK(1, "remove() on a detached node is a no-op");
    pf_node_destroy(ul);            /* wrappers b,t die with it; ASan checks the free */
    pf_node_destroy(pf_dom_document(d));
    CHECK(pf_dom_body(d) == body, "destroy() refuses the document node");

    d2 = pf_dom_parse("<p>other</p>", 12, NULL);
    CHECK(pf_node_append_child(body, pf_dom_body(d2)) == PF_DOM_ERR_WRONG_DOC, "nodes of another document are refused");
    pf_dom_free(d2);

    /* text content */
    printf("text content\n");
    CHECK(pf_node_set_inner_html(body, "<div>a<b>b</b><!--no--><script>s</script> c</div>", 49) == PF_DOM_OK, "set up");
    x = pf_node_first_child(body);
    check_text(x, "abs c", "textContent joins text, skips comments, includes script");
    CHECK(pf_node_text_content(pf_dom_document(d), NULL) == NULL, "textContent of the document is NULL");
    CHECK(pf_node_set_text_content(x, "1 < 2 & \"q\"", 11) == PF_DOM_OK, "set textContent on an element");
    check_shape(x, "div('1 < 2 & \"q\"')", "children replaced by one text node");
    check_inner(x, "1 &lt; 2 &amp; \"q\"", "and it serializes escaped");
    t = pf_node_first_child(x);
    CHECK(pf_node_set_data(t, "new", 3) == PF_DOM_OK, "set_data on a text node");
    check_str(pf_node_data(t, NULL), "new", "text data replaced");
    CHECK(pf_node_set_text_content(t, "newer", 5) == PF_DOM_OK, "set textContent on a text node");
    check_text(x, "newer", "read back through the parent");
    CHECK(pf_node_set_text_content(x, "", 0) == PF_DOM_OK && pf_node_first_child(x) == NULL, "empty textContent removes all children");
    CHECK(pf_node_data(x, NULL) == NULL && pf_node_set_data(x, "x", 1) == PF_DOM_ERR_TYPE, "data calls on an element fail softly");

    pf_dom_free(d);
}

static void test_inner_html(void) {
    PfDoc *d, *d2;
    PfNode *div, *tr, *table, *ta, *sc, *n;
    char *s1, *s2;
    size_t len = 0;
    const char *page =
        "<!DOCTYPE html><html lang=en><head><title>T &amp; t</title><style>a>b{}</style></head>"
        "<body bgcolor=white><div id=d>old <b>stuff</b></div><table id=t><tr id=r><td>x</table>"
        "<textarea id=ta></textarea><script id=sc></script><p>caf\xc3\xa9 &lt;tag&gt; &nbsp;<br><img src=\"a b.gif\" alt='\"q\"'>"
        "</body></html>";

    printf("innerHTML and serialization\n");

    d = pf_dom_parse(page, strlen(page), NULL);
    div = pf_dom_get_element_by_id(d, "d");
    tr = pf_dom_get_element_by_id(d, "r");
    table = pf_dom_get_element_by_id(d, "t");
    ta = pf_dom_get_element_by_id(d, "ta");
    sc = pf_dom_get_element_by_id(d, "sc");

    check_inner(div, "old <b>stuff</b>", "innerHTML getter");
    s1 = pf_node_outer_html(div, &len);
    check_str(s1, "<div id=\"d\">old <b>stuff</b></div>", "outerHTML getter");
    CHECK(s1 != NULL && len == strlen(s1), "serialized length is reported");
    pf_free(s1);

    CHECK(pf_node_set_inner_html(div, "<p>a<p>b<i>c", 12) == PF_DOM_OK, "set innerHTML");
    check_shape(div, "div(p('a'),p('b',i('c')))", "fragment parsed with normal HTML rules");
    check_inner(div, "<p>a</p><p>b<i>c</i></p>", "serialize closes what was left open");
    CHECK(pf_node_doc(pf_node_first_child(div)) == d, "new nodes belong to the document");

    CHECK(pf_node_set_inner_html(tr, "<td>1<td>2", 10) == PF_DOM_OK, "set innerHTML on a <tr>");
    check_shape(tr, "tr(td('1'),td('2'))", "parsed in table-row context: cells are kept");
    CHECK(pf_node_set_inner_html(table, "<tr><td>q", 9) == PF_DOM_OK, "set innerHTML on a <table>");
    check_shape(table, "table(tbody(tr(td('q'))))", "table context: tbody implied");
    CHECK(pf_node_set_inner_html(div, "<td>cell</td><tr>row", 20) == PF_DOM_OK, "table parts set on a <div>");
    check_shape(div, "div('cellrow')", "div context: stray td/tr tags are dropped");
    CHECK(pf_node_set_inner_html(ta, "<b>x</b>&amp;", 13) == PF_DOM_OK, "set innerHTML on a <textarea>");
    check_shape(ta, "textarea('<b>x</b>&')", "textarea context: markup is text");
    CHECK(pf_node_set_inner_html(sc, "if (a<b) x = \"</div>\";", 22) == PF_DOM_OK, "set innerHTML on a <script>");
    check_shape(sc, "script('if (a<b) x = \"</div>\";')", "script context: raw text");
    CHECK(pf_node_set_inner_html(div, "", 0) == PF_DOM_OK && pf_node_first_child(div) == NULL, "empty innerHTML clears the element");
    CHECK(pf_node_set_inner_html(div, "x\xff", 2) == PF_DOM_OK, "innerHTML with an invalid byte");
    check_shape(div, "div('x\xef\xbf\xbd')", "stored as U+FFFD");
    n = pf_node_first_child(div);
    CHECK(pf_node_set_inner_html(n, "x", 1) == PF_DOM_ERR_TYPE, "innerHTML on a text node -> type error");
    CHECK(pf_node_set_inner_html(div, "<b>one</b> two <!--c-->", 23) == PF_DOM_OK, "innerHTML again");
    check_inner(div, "<b>one</b> two <!--c-->", "exact round trip of well-formed markup");

    /* whole-document round trip: serialize, parse that, serialize again */
    s1 = pf_node_outer_html(pf_dom_document(d), &len);
    CHECK(s1 != NULL && strncmp(s1, "<!DOCTYPE html><html lang=\"en\"><head><title>T &amp; t</title><style>a>b{}</style></head><body bgcolor=\"white\">", 110) == 0,
          "document outerHTML starts with doctype, html, head");
    CHECK(s1 != NULL && strstr(s1, "<p>caf\xc3\xa9 &lt;tag&gt; &nbsp;<br><img src=\"a b.gif\" alt=\"&quot;q&quot;\"></p></body></html>") != NULL,
          "void elements, quotes and nbsp serialize the browser way");
    d2 = pf_dom_parse(s1, len, NULL);
    s2 = pf_node_outer_html(pf_dom_document(d2), NULL);
    CHECK(s1 != NULL && s2 != NULL && strcmp(s1, s2) == 0, "serialize -> parse -> serialize is stable");
    if (s1 && s2 && strcmp(s1, s2) != 0) printf("        1: %s\n        2: %s\n", s1, s2);
    {
        char *a = shape(pf_dom_document(d)), *b = shape(pf_dom_document(d2));
        CHECK(strcmp(a, b) == 0, "reparsed tree has the same shape");
        free(a); free(b);
    }
    pf_free(s1); pf_free(s2);
    pf_dom_free(d2);
    pf_dom_free(d);

    /* The one known place where serialize -> parse is not exact: the HTML
     * parser drops one newline right after <pre>/<textarea>, and (like
     * today's browsers) the serializer does not add one back. */
    d = pf_dom_parse("<pre>\n\nkeep</pre><textarea>\nt</textarea>", 40, NULL);
    check_shape(pf_dom_body(d), "body(pre('\nkeep'),textarea('t'))", "first newline after <pre>/<textarea> is dropped by the parser");
    check_inner(pf_dom_body(d), "<pre>\nkeep</pre><textarea>t</textarea>", "and the serializer writes the tree as it is");
    pf_dom_free(d);
}

static void test_selectors(void) {
    PfDoc *d;
    PfNode *doc, *n, *nav, *out = (PfNode *) 1;
    PfNodeList *l = NULL;
    int m = -1;
    const char *page =
        "<div id=nav class='menu top'><a href='/a' class=first>A</a> <a href='http://x/b.html' target=_blank>B</a>"
        "<span><a name=anchor>C</a></span></div>"
        "<table class=data><tr><td>1<td class=num>2<tr class=odd><td>3<td class='num big'>4</table>"
        "<p>para <b>bold</b></p><p class=menu>second</p><input type=checkbox checked><input type=text disabled>";

    printf("querySelector / querySelectorAll / matches\n");

    d = pf_dom_parse(page, strlen(page), NULL);
    doc = pf_dom_document(d);
    nav = qs(doc, "#nav");

    CHECK(nav != NULL && pf_node_is(nav, "div"), "#id");
    CHECK(qsa_count(doc, "a") == 3, "type selector");
    CHECK(qsa_count(doc, ".menu") == 2, ".class");
    CHECK(qsa_count(doc, "div.menu.top") == 1, "compound type.class.class");
    CHECK(qsa_count(doc, "#nav > a") == 2, "child combinator");
    CHECK(qsa_count(doc, "#nav a") == 3, "descendant combinator");
    CHECK(qsa_count(doc, "a + a") == 1, "adjacent sibling combinator");
    CHECK(qsa_count(doc, "a ~ span") == 1, "general sibling combinator");
    CHECK(qsa_count(doc, "a[href]") == 2, "[attr]");
    CHECK(qsa_count(doc, "a[target=_blank]") == 1 && qsa_count(doc, "a[target=\"_blank\"]") == 1, "[attr=value], quoted or not");
    CHECK(qsa_count(doc, "a[href^='http']") == 1 && qsa_count(doc, "a[href$='.html']") == 1 && qsa_count(doc, "a[href*='x/']") == 1,
          "[attr^=] [attr$=] [attr*=]");
    CHECK(qsa_count(doc, "td[class~=num]") == 2, "[attr~=]");
    CHECK(qsa_count(doc, "td.num, p.menu, #nav") == 4, "selector list");
    CHECK(qsa_count(doc, "a, a[href], .first") == 3, "a node matched by several selectors is listed once");
    CHECK(qsa_count(doc, "table td") == 4 && qsa_count(doc, "table > td") == 0 && qsa_count(doc, "table > tbody > tr > td") == 4,
          "implied tbody is visible to selectors");
    CHECK(qsa_count(doc, "tr:first-child td:last-child") == 1 && qsa_count(doc, "td:nth-child(2)") == 2 && qsa_count(doc, "tr:nth-child(odd)") == 1,
          ":first-child :last-child :nth-child()");
    CHECK(qsa_count(doc, "p:not(.menu)") == 1, ":not()");
    CHECK(qsa_count(doc, "div:has(> span)") == 1 && qsa_count(doc, "p:has(b)") == 1, ":has()");
    CHECK(qsa_count(doc, ":is(td, p).menu") == 1, ":is()");
    CHECK(qsa_count(doc, "input:checked") == 1 && qsa_count(doc, "input:disabled") == 1 && qsa_count(doc, "input:enabled") == 1,
          ":checked :disabled :enabled");
    CHECK(qsa_count(doc, "A") == 3 && qsa_count(doc, "DIV#nav") == 1, "type selectors are case-insensitive in HTML");
    CHECK(qsa_count(doc, "*") == count_tag(doc, "*"), "* matches every element");
    CHECK(qsa_count(doc, "blink") == 0, "no match -> empty list, not an error");

    n = qs(doc, "a");
    check_text(n, "A", "querySelector returns the first match in document order");
    n = qs(doc, "p.menu, a.first");
    check_text(n, "A", "first in document order, not in selector order");
    CHECK(pf_node_query_selector_all(doc, "p, b, a[name]", &l) == PF_DOM_OK && l->count == 4
          && pf_node_is(l->items[0], "a") && pf_node_is(l->items[1], "p") && pf_node_is(l->items[2], "b") && pf_node_is(l->items[3], "p"),
          "querySelectorAll list is in document order");
    pf_nodelist_free(l);

    CHECK(qsa_count(nav, "a") == 3 && qsa_count(nav, "div") == 0, "scoped to the root's descendants; root itself excluded");
    CHECK(qsa_count(nav, "span a") == 1, "scoped search with a combinator");
    CHECK(pf_node_query_selector(doc, "marquee", &out) == PF_DOM_OK && out == NULL, "no match: OK with NULL result");

    out = (PfNode *) 1;
    CHECK(pf_node_query_selector(doc, "a[", &out) == PF_DOM_ERR_SYNTAX && out == NULL, "bad selector -> syntax error");
    l = (PfNodeList *) 1;
    CHECK(pf_node_query_selector_all(doc, "td >", &l) == PF_DOM_ERR_SYNTAX && l == NULL, "dangling combinator -> syntax error");
    CHECK(pf_node_query_selector(doc, "", &out) == PF_DOM_ERR_SYNTAX, "empty selector -> syntax error");
    CHECK(pf_node_query_selector(doc, "p,,b", &out) == PF_DOM_ERR_SYNTAX, "empty list item -> syntax error");
    CHECK(pf_node_query_selector(doc, "a:nope", &out) == PF_DOM_ERR_SYNTAX, "unknown pseudo-class -> syntax error");
    CHECK(qsa_count(doc, "a") == 3, "selector engine still works after syntax errors");

    CHECK(pf_node_matches(nav, "div.menu", &m) == PF_DOM_OK && m == 1, "matches(): yes");
    CHECK(pf_node_matches(nav, "body > div:first-child", &m) == PF_DOM_OK && m == 1, "matches() looks at ancestors");
    CHECK(pf_node_matches(nav, "p, span", &m) == PF_DOM_OK && m == 0, "matches(): no");
    CHECK(pf_node_matches(nav, "..", &m) == PF_DOM_ERR_SYNTAX, "matches(): syntax error");
    CHECK(pf_node_matches(pf_node_first_child(pf_node_first_child(nav)), "a", &m) == PF_DOM_ERR_TYPE, "matches() on a text node -> type error");

    /* selectors see mutations */
    n = pf_dom_create_element(d, "a");
    pf_attr_set(n, "class", "added", 5);
    pf_node_append_child(nav, n);
    CHECK(qsa_count(doc, "a") == 4 && qs(doc, "#nav > a.added") == n, "selectors see a newly appended element");
    pf_node_remove(n);
    CHECK(qsa_count(doc, "a") == 3 && qs(doc, "a.added") == NULL, "and stop seeing it after removal");

    pf_dom_free(d);
}

static void test_null_safety(void) {
    PfNode *out = NULL;
    PfNodeList *l = NULL;
    int m = 0;

    printf("NULL arguments never crash\n");

    pf_dom_free(NULL);
    pf_free(NULL);
    pf_nodelist_free(NULL);
    pf_node_remove(NULL);
    pf_node_destroy(NULL);
    pf_node_set_user(NULL, &m);
    CHECK(pf_dom_document(NULL) == NULL && pf_dom_root(NULL) == NULL && pf_dom_head(NULL) == NULL && pf_dom_body(NULL) == NULL
          && pf_node_doc(NULL) == NULL, "document accessors");
    CHECK(pf_node_type(NULL) == PF_NODE_UNKNOWN && pf_node_parent(NULL) == NULL && pf_node_first_child(NULL) == NULL
          && pf_node_last_child(NULL) == NULL && pf_node_next_sibling(NULL) == NULL && pf_node_prev_sibling(NULL) == NULL
          && pf_node_tag(NULL) == NULL && !pf_node_is(NULL, "a") && pf_node_user(NULL) == NULL, "walking");
    CHECK(pf_attr_get(NULL, "a", NULL) == NULL && !pf_attr_has(NULL, "a") && pf_attr_set(NULL, "a", "b", 1) == PF_DOM_ERR_ARG
          && pf_attr_remove(NULL, "a") == PF_DOM_ERR_ARG && pf_attr_first(NULL) == NULL && pf_attr_next(NULL) == NULL
          && pf_attr_name(NULL, NULL) == NULL && strcmp(pf_attr_value(NULL, NULL), "") == 0, "attributes");
    CHECK(pf_node_data(NULL, NULL) == NULL && pf_node_set_data(NULL, "a", 1) == PF_DOM_ERR_ARG
          && pf_node_text_content(NULL, NULL) == NULL && pf_node_set_text_content(NULL, "a", 1) == PF_DOM_ERR_ARG, "text");
    CHECK(pf_dom_create_element(NULL, "a") == NULL && pf_dom_create_text(NULL, "a", 1) == NULL
          && pf_dom_create_comment(NULL, "a", 1) == NULL && pf_dom_create_fragment(NULL) == NULL
          && pf_node_clone(NULL, 1) == NULL && pf_node_remove_child(NULL, NULL) == PF_DOM_ERR_ARG, "creation and mutation");
    CHECK(pf_node_set_inner_html(NULL, "a", 1) == PF_DOM_ERR_ARG && pf_node_inner_html(NULL, NULL) == NULL
          && pf_node_outer_html(NULL, NULL) == NULL, "HTML in/out");
    CHECK(pf_dom_get_element_by_id(NULL, "a") == NULL && pf_node_get_elements_by_tag(NULL, "a") == NULL
          && pf_node_query_selector(NULL, "a", &out) == PF_DOM_ERR_ARG && pf_node_query_selector_all(NULL, "a", &l) == PF_DOM_ERR_ARG
          && pf_node_matches(NULL, "a", &m) == PF_DOM_ERR_ARG, "lookup");
    CHECK(strcmp(pf_dom_status_str(PF_DOM_ERR_SYNTAX), "selector syntax error") == 0 && strncmp(pf_dom_engine(), "lexbor ", 7) == 0,
          "status names and engine name");
}

static void test_deep(void) {
    PfDoc *d;
    Str b = { NULL, 0, 0 };
    int i;
    const int depth = 20000;
    char *s;
    size_t len = 0;
    PfNode *n;

    printf("deep nesting (no recursion blow-up)\n");

    for (i = 0; i < depth; i++) str_adds(&b, "<div>");
    str_adds(&b, "bottom");
    d = pf_dom_parse(b.s, b.len, NULL);
    CHECK(d != NULL, "20000 nested <div> parse");
    CHECK(count_tag(pf_dom_document(d), "div") == (size_t) depth, "all 20000 are in the tree");
    check_text(pf_dom_body(d), "bottom", "textContent through 20000 levels");
    s = pf_node_outer_html(pf_dom_body(d), &len);
    CHECK(s != NULL && len == (size_t) depth * 11 + 6 + 13, "serialize 20000 levels");
    pf_free(s);
    CHECK(qsa_count(pf_dom_document(d), "div > div > div") == (size_t) depth - 2, "selector over 20000 levels");
    n = pf_node_clone(pf_dom_body(d), 1);
    CHECK(n != NULL, "deep clone of 20000 levels");
    pf_node_destroy(n);
    pf_dom_free(d);
    free(b.s);

    b.s = NULL; b.len = b.cap = 0;
    for (i = 0; i < depth; i++) str_adds(&b, "<b><i><font size=1>");
    str_adds(&b, "x<p>y");
    d = pf_dom_parse(b.s, b.len, NULL);
    CHECK(d != NULL && doc_utf8_ok(d), "60000 nested formatting elements + a block parse and serialize");
    pf_dom_free(d);
    free(b.s);

    b.s = NULL; b.len = b.cap = 0;
    for (i = 0; i < 3000; i++) str_adds(&b, "<table><tr><td>");
    d = pf_dom_parse(b.s, b.len, NULL);
    CHECK(d != NULL && count_tag(pf_dom_document(d), "table") == 3000, "3000 nested tables");
    pf_dom_free(d);
    free(b.s);
}

/* Review fixes: replaced children survive (a script may hold them), one
 * U+FFFD per maximal invalid UTF-8 run, UTF-16 label aliases. */
static void test_review_fixes(void) {
    static const char page[] = "<p id=a><b>old</b> text</p><p id=c><i>x</i></p>";
    PfDoc *d = pf_dom_parse(page, sizeof(page) - 1, "utf-8");
    PfNode *p = pf_dom_get_element_by_id(d, "a"), *c = pf_dom_get_element_by_id(d, "c");
    PfNode *old = pf_node_first_child(p), *old2 = pf_node_first_child(c);
    int tag = 42;
    char *t;
    printf("review fixes\n");
    pf_node_set_user(old, &tag);
    CHECK(pf_node_set_inner_html(p, "<em>new</em>", 12) == PF_DOM_OK, "innerHTML replaces children");
    CHECK(pf_node_parent(old) == NULL, "old child is detached, not destroyed");
    CHECK(pf_node_user(old) == &tag, "old child keeps its user slot");
    t = pf_node_text_content(old, NULL);
    CHECK(t && strcmp(t, "old") == 0, "old child still readable after innerHTML");
    pf_free(t);
    CHECK(pf_node_append_child(c, old) == PF_DOM_OK && pf_node_parent(old) == c,
          "old child can be inserted again");
    CHECK(pf_node_set_text_content(c, "plain", 5) == PF_DOM_OK, "textContent replaces children");
    CHECK(pf_node_parent(old2) == NULL && pf_node_parent(old) == NULL, "textContent detaches");
    t = pf_node_text_content(old2, NULL);
    CHECK(t && strcmp(t, "x") == 0, "detached child readable after textContent");
    pf_free(t);
    pf_dom_free(d);

    {   /* E2 82 is one incomplete sequence: one U+FFFD; C0 and FF are one each */
        static const char bad[] = "<p id=u>\xe2\x82 X\xf0\x9f\x98 Y\xc0\xaf Z</p>";
        PfDoc *d2 = pf_dom_parse(bad, sizeof(bad) - 1, "utf-8");
        char *u = pf_node_text_content(pf_dom_get_element_by_id(d2, "u"), NULL);
        CHECK(u && strcmp(u, "\xef\xbf\xbd X\xef\xbf\xbd Y\xef\xbf\xbd\xef\xbf\xbd Z") == 0,
              "one U+FFFD per maximal invalid UTF-8 subpart");
        pf_free(u);
        pf_dom_free(d2);
    }
    {
        static const char le[] = "<\0p\0>\0h\0i\0<\0/\0p\0>\0";
        static const char be[] = "\0<\0p\0>\0h\0i\0<\0/\0p\0>";
        PfDoc *d3 = pf_dom_parse(le, sizeof(le) - 1, "unicodefeff");
        PfDoc *d4 = pf_dom_parse(be, sizeof(be) - 1, "unicodeFFFE");
        char *a3 = pf_node_text_content(pf_dom_body(d3), NULL);
        char *a4 = pf_node_text_content(pf_dom_body(d4), NULL);
        CHECK(a3 && strcmp(a3, "hi") == 0 && !pf_dom_charset_unsupported(d3), "label unicodefeff = UTF-16LE");
        CHECK(a4 && strcmp(a4, "hi") == 0 && !pf_dom_charset_unsupported(d4), "label unicodefffe = UTF-16BE");
        pf_free(a3); pf_free(a4);
        pf_dom_free(d3); pf_dom_free(d4);
    }
}

static void test_big_page(size_t megabytes, int bench) {
    size_t len = 0, rows = 0, out_len = 0;
    char *html = make_big_page(megabytes * 1024 * 1024, &len, &rows);
    PfDoc *d;
    PfNode *doc;
    double t0, t1, t2, t3, t4, t5;
    long kb0 = peak_kb(), kb1;
    char idbuf[32];
    char *out;
    size_t ntd, ntr, nsel;

    printf("big page: %lu bytes, %lu table rows, every cell and row left unclosed\n",
           (unsigned long) len, (unsigned long) rows);

    t0 = now_ms();
    d = pf_dom_parse(html, len, NULL);
    t1 = now_ms();
    kb1 = peak_kb();
    CHECK(d != NULL, "big page parses");
    doc = pf_dom_document(d);

    ntr = count_tag(doc, "tr");
    ntd = count_tag(doc, "td");
    t2 = now_ms();
    CHECK(ntr == rows && ntd == rows * 3, "every row and cell is in the tree");
    CHECK(count_tag(doc, "tbody") == 1 && count_tag(doc, "table") == 1, "one table, one implied tbody");

    sprintf(idbuf, "p%lu", (unsigned long) (rows - 1));
    CHECK(pf_node_is(pf_dom_get_element_by_id(d, idbuf), "td"), "getElementById of the very last cell");
    t3 = now_ms();
    nsel = qsa_count(doc, "tr > td[align=right]");
    t4 = now_ms();
    CHECK(nsel == rows, "querySelectorAll over the whole page");
    CHECK(qsa_count(doc, "td i") == rows && qsa_count(doc, "b > i") == rows, "misnested <b><i></b></i> fixed in every row");

    out = pf_node_outer_html(doc, &out_len);
    t5 = now_ms();
    CHECK(out != NULL && out_len > len, "big page serializes");
    CHECK(out != NULL && utf8_ok(out, out_len), "serialized big page is valid UTF-8");
    pf_free(out);

    pf_dom_free(d);
    free(html);
    CHECK(1, "big page freed");

    printf("  parse %.1f ms (%.1f MB/s) | tag lists %.1f ms | by-id (last) %.1f ms | "
           "querySelectorAll %.1f ms | serialize %.1f ms\n",
           t1 - t0, ((double) len / 1048576.0) / ((t1 - t0) / 1000.0),
           t2 - t1, t3 - t2, t4 - t3, t5 - t4);
    if (bench) {
        printf("  peak RSS before parse %ld KB, after parse %ld KB -> tree costs about %ld KB (%.1fx the HTML)\n",
               kb0, kb1, kb1 - kb0, (double) (kb1 - kb0) * 1024.0 / (double) len);
        printf("  sizeof(void*) = %u, engine = %s\n", (unsigned) sizeof(void *), pf_dom_engine());
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--bench") == 0) {
        test_big_page(argc > 2 ? (size_t) atoi(argv[2]) : 2, 1);
        printf("%s\n", fails ? "BENCH: FAILURES" : "BENCH: ok");
        return fails ? 1 : 0;
    }

    printf("engine: %s\n", pf_dom_engine());
    test_implied();
    test_tables_1996();
    test_misnested();
    test_rawtext_comments();
    test_entities_encoding();
    test_lookup_attrs();
    test_mutation();
    test_inner_html();
    test_selectors();
    test_null_safety();
    test_deep();
    test_review_fixes();
    test_big_page(2, 0);

    printf("\n%d checks, %d failed\n", checks, fails);
    printf("%s\n", fails ? "SOME TESTS FAILED" : "ALL TESTS PASSED");
    return fails ? 1 : 0;
}
