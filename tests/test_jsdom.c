/* SPDX-License-Identifier: MIT
 * Tests for pocketfox_jsdom (JavaScript <-> DOM bindings).
 *
 * Build and run from the repo root (see tests/run_jsdom_tests.sh):
 *   sh tests/run_jsdom_tests.sh
 *
 * Written in C89 so it also builds with Tiger's gcc 4.0. The host side
 * (script fetch, network, storage, dialogs, navigation) is stubbed below.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pocketfox_js.h"
#include "pocketfox_dom.h"
#include "pocketfox_jsdom.h"

static int fails = 0;
static int passes = 0;

/* ---- stub host ------------------------------------------------------ */

static char cap[65536];          /* console: each message + '\n' */
static size_t cap_len = 0;

static char hostlog[8192];       /* navigate / alert / submit / ... */

#define MAX_REQ 16
static struct {
    int id;
    char method[16];
    char url[256];
    char headers[512];
    char body[512];
    char origin[128];
    int same_origin;
    int cancelled;
} reqs[MAX_REQ];
static int nreq = 0;

static struct { const char *url; const char *body; } scripts[16];
static int nscripts = 0;
static int releases = 0;
static int fetches = 0;

static char storage[2][4096];
static int storage_saves = 0;
static int storage_loads = 0;
static char cookies[512];
static int changed_calls = 0;
static int confirm_answer = 1;
static PfJsPage *sync_page = NULL;   /* answer network requests at once */
static const char *storage_big = NULL;   /* overrides storage[0] */
static char storage_origin[128];

static void host_reset(void) {
    cap_len = 0; cap[0] = '\0';
    hostlog[0] = '\0';
    nreq = 0; nscripts = 0; releases = 0; fetches = 0;
    storage[0][0] = storage[1][0] = '\0';
    storage_saves = storage_loads = 0;
    cookies[0] = '\0';
    changed_calls = 0;
    confirm_answer = 1;
    sync_page = NULL;
    storage_big = NULL;
    storage_origin[0] = '\0';
    memset(reqs, 0, sizeof(reqs));
}

static void logf2(const char *a, const char *b) {
    if (strlen(hostlog) + strlen(a) + strlen(b) + 2 < sizeof(hostlog)) {
        strcat(hostlog, a);
        strcat(hostlog, b);
        strcat(hostlog, "\n");
    }
}

static void h_console(void *ctx, int level, const char *msg, size_t len) {
    (void)ctx; (void)level;
    if (cap_len + len + 2 < sizeof(cap)) {
        memcpy(cap + cap_len, msg, len);
        cap_len += len;
        cap[cap_len++] = '\n';
        cap[cap_len] = '\0';
    }
}

static int h_fetch(void *ctx, const char *url, char **data, size_t *len) {
    int i;
    (void)ctx;
    fetches++;
    for (i = 0; i < nscripts; i++) {
        if (strcmp(scripts[i].url, url) == 0) {
            *len = strlen(scripts[i].body);
            *data = (char *)malloc(*len + 1);
            memcpy(*data, scripts[i].body, *len + 1);
            return 0;
        }
    }
    return -1;
}

static void h_release(void *ctx, char *data) {
    (void)ctx;
    releases++;
    free(data);
}

static void h_net_request(void *ctx, int id, const PfJsdomRequest *req) {
    (void)ctx;
    if (nreq < MAX_REQ) {
        reqs[nreq].id = id;
        sprintf(reqs[nreq].method, "%.15s", req->method);
        sprintf(reqs[nreq].url, "%.255s", req->url);
        sprintf(reqs[nreq].headers, "%.511s", req->headers);
        sprintf(reqs[nreq].body, "%.511s", req->body ? req->body : "(null)");
        sprintf(reqs[nreq].origin, "%.127s", req->origin);
        reqs[nreq].same_origin = req->same_origin;
        nreq++;
    }
    if (sync_page != NULL)
        pf_jsdom_net_done(sync_page, id, 200, "Content-Type: text/plain\r\n",
                          "sync!", 5, NULL);
}

static void h_net_cancel(void *ctx, int id) {
    int i;
    (void)ctx;
    for (i = 0; i < nreq; i++)
        if (reqs[i].id == id)
            reqs[i].cancelled = 1;
}

static void h_navigate(void *ctx, const char *url, int replace) {
    (void)ctx;
    logf2(replace ? "replace " : "navigate ", url);
}

static void h_history(void *ctx, int delta) {
    char b[32];
    (void)ctx;
    sprintf(b, "%d", delta);
    logf2("history ", b);
}

static void h_submit(void *ctx, PfNode *form, PfNode *submitter) {
    const char *id = pf_attr_get(form, "id", NULL);
    (void)ctx;
    logf2(submitter ? "submit+button " : "submit ", id ? id : "?");
}

static const char *h_cookie_get(void *ctx, const char *url) {
    (void)ctx; (void)url;
    return cookies[0] ? cookies : NULL;
}

static void h_cookie_set(void *ctx, const char *url, const char *cookie) {
    size_t n = 0;
    (void)ctx; (void)url;
    while (cookie[n] != '\0' && cookie[n] != ';')
        n++;
    if (cookies[0])
        strcat(cookies, "; ");
    strncat(cookies, cookie, n);
}

static const char *h_storage_load(void *ctx, const char *origin, int kind) {
    (void)ctx;
    sprintf(storage_origin, "%.127s", origin);
    storage_loads++;
    if (storage_big != NULL && kind == 0)
        return storage_big;
    return storage[kind][0] ? storage[kind] : NULL;
}

static void h_storage_save(void *ctx, const char *origin, int kind,
                           const char *data, size_t len) {
    (void)ctx; (void)origin;
    storage_saves++;
    if (len < sizeof(storage[0]))
        memcpy(storage[kind], data, len + 1);
}

static void h_alert(void *ctx, const char *msg) {
    (void)ctx;
    logf2("alert ", msg);
}

static int h_confirm(void *ctx, const char *msg) {
    (void)ctx;
    logf2("confirm ", msg);
    return confirm_answer;
}

static const char *h_prompt(void *ctx, const char *msg, const char *def) {
    (void)ctx;
    logf2("prompt ", msg);
    return (strcmp(def, "cancel") == 0) ? NULL : "typed";
}

static void h_changed(void *ctx) {
    (void)ctx;
    changed_calls++;
}

static void config(PfJsdomConfig *c) {
    memset(c, 0, sizeof(*c));
    c->max_ms = 2000;
    c->user_agent = "Mozilla/5.0 (Macintosh; PPC Mac OS X 10.4) PocketFox/1.0";
    c->host.console = h_console;
    c->host.fetch_script = h_fetch;
    c->host.release = h_release;
    c->host.net_request = h_net_request;
    c->host.net_cancel = h_net_cancel;
    c->host.navigate = h_navigate;
    c->host.history_go = h_history;
    c->host.submit = h_submit;
    c->host.cookie_get = h_cookie_get;
    c->host.cookie_set = h_cookie_set;
    c->host.storage_load = h_storage_load;
    c->host.storage_save = h_storage_save;
    c->host.alert = h_alert;
    c->host.confirm = h_confirm;
    c->host.prompt = h_prompt;
    c->host.changed = h_changed;
}

/* ---- helpers --------------------------------------------------------- */

static PfDoc *doc = NULL;
static PfJsPage *page = NULL;

#define BASE "http://example.com/dir/page.html?q=1#top"

static const char *base_url = BASE;

static void open_cfg(const char *html, const PfJsdomConfig *c) {
    host_reset();
    doc = pf_dom_parse_ex(html, strlen(html), "utf-8", PF_DOM_PARSE_SCRIPTING);
    page = pf_jsdom_new(doc, base_url, c);
    if (doc == NULL || page == NULL) {
        printf("  FATAL: cannot create page\n");
        exit(2);
    }
}

static void open_page(const char *html) {
    PfJsdomConfig c;
    config(&c);
    open_cfg(html, &c);
}

static void close_page(void) {
    pf_jsdom_free(page);
    pf_dom_free(doc);
    page = NULL;
    doc = NULL;
}

static void check(const char *name, int ok) {
    if (ok) {
        passes++;
    } else {
        printf("  FAIL: %s\n", name);
        fails++;
    }
}

static void check_str(const char *name, const char *got, const char *want) {
    if (strcmp(got, want) == 0) {
        passes++;
    } else {
        printf("  FAIL: %s\n    got:  [%s]\n    want: [%s]\n", name, got,
               want);
        fails++;
    }
}

static void cap_reset(void) { cap_len = 0; cap[0] = '\0'; }

static int ev(const char *src) {
    char err[512];
    int rc = pf_jsdom_eval(page, src, strlen(src), "test.js", err,
                           sizeof(err));
    if (rc != PF_JS_OK) {
        size_t n = strlen(err);
        if (cap_len + n + 12 < sizeof(cap)) {
            sprintf(cap + cap_len, "ERR%d %s\n", rc, err);
            cap_len += strlen(cap + cap_len);
        }
    }
    return rc;
}

/* Evaluate src and compare everything logged with 'want'. */
static void expect(const char *name, const char *src, const char *want) {
    cap_reset();
    ev(src);
    check_str(name, cap, want);
}

/* Pump until nothing is pending (timers included), at most ~2 s. */
static void drain(void) {
    double start = pf_js_now_ms();
    double d;
    while ((d = pf_jsdom_next_delay(page)) >= 0.0 &&
           pf_js_now_ms() - start < 2000.0) {
        if (d > 0.0) {
            double until = pf_js_now_ms() + d;
            while (pf_js_now_ms() < until)
                ;
        }
        pf_jsdom_pump(page);
    }
}

static PfNode *byid(const char *id) {
    return pf_dom_get_element_by_id(doc, id);
}

static void section(const char *s) { printf("%s\n", s); }

/* ---- tests ----------------------------------------------------------- */

static void test_basics(void) {
    section("globals and node basics");
    open_page("<!DOCTYPE html><html><head><title> My  Page </title></head>"
              "<body><div id=a class='x y'><p>one</p>two<!--c--><span>three"
              "</span></div></body></html>");
    expect("window is the global",
           "console.log(window === globalThis, self === window, "
           "typeof document, document.defaultView === window)",
           "true true object true\n");
    expect("document parts",
           "console.log(document.nodeType, document.nodeName, "
           "document.documentElement.tagName, document.head.tagName, "
           "document.body.tagName, document.title, document.readyState)",
           "9 #document HTML HEAD BODY My Page loading\n");
    expect("node fields",
           "var a = document.getElementById('a');"
           "console.log(a.nodeType, a.nodeName, a.tagName, a.localName, "
           "a.id, a.className, a.childNodes.length, a.children.length, "
           "a.firstChild.tagName, a.lastChild.tagName, "
           "a.firstChild.nextSibling.nodeType, "
           "a.firstChild.nextSibling.nodeValue, "
           "a.childNodes[2].nodeType, a.childNodes[2].data, "
           "a.parentNode === document.body, a.ownerDocument === document, "
           "document.parentNode, a.firstChild.previousSibling)",
           "1 DIV DIV div a x y 4 2 P SPAN 3 two 8 c true true null null\n");
    expect("element traversal",
           "console.log(a.firstElementChild.tagName, "
           "a.lastElementChild.tagName, "
           "a.firstElementChild.nextElementSibling.tagName, "
           "a.lastElementChild.previousElementSibling.tagName, "
           "a.childElementCount, a.parentElement.tagName, "
           "document.documentElement.parentElement, a.isConnected, "
           "a.contains(a.firstChild.firstChild), a.hasChildNodes())",
           "P SPAN SPAN P 2 BODY null true true true\n");
    expect("instanceof",
           "console.log(a instanceof Node, a instanceof Element, "
           "a instanceof HTMLElement, a instanceof HTMLDivElement, "
           "a instanceof HTMLInputElement, a.firstChild.firstChild instanceof "
           "Text, document instanceof Document, a instanceof EventTarget, "
           "a.childNodes instanceof NodeList, Array.isArray(a.childNodes), "
           "a.childNodes.item(0) === a.firstChild, Node.ELEMENT_NODE, "
           "a.TEXT_NODE)",
           "true true true true false true true true true true true 1 3\n");
    expect("textContent / innerHTML / outerHTML get",
           "console.log(a.textContent); console.log(a.innerHTML); "
           "console.log(a.firstChild.outerHTML)",
           "onetwothree\n<p>one</p>two<!--c--><span>three</span>\n"
           "<p>one</p>\n");
    expect("illegal constructor",
           "try { new HTMLElement() } catch (e) { console.log(e.name) }",
           "TypeError\n");
    expect("title setter",
           "document.title = 'New'; console.log(document.title, "
           "document.querySelector('title').textContent)",
           "New New\n");
    expect("navigator and screen",
           "console.log(navigator.userAgent, innerWidth, screen.height, "
           "typeof performance.now(), matchMedia('(min-width:1px)').matches)",
           "Mozilla/5.0 (Macintosh; PPC Mac OS X 10.4) PocketFox/1.0 1024 "
           "768 number false\n");
    close_page();
}

static void test_identity(void) {
    PfNode *x;
    section("wrapper identity and lifetime");
    open_page("<body><div id=a><p id=p>one</p></div><div id=x>gone</div>"
              "<ul id=u><li>1<li>2</ul></body>");
    expect("same node, same object",
           "var a = document.getElementById('a');"
           "console.log(a === document.getElementById('a'), "
           "a.firstChild === a.firstChild, "
           "a.firstChild === document.querySelector('#p'), "
           "a.firstChild.parentNode === a, "
           "document.body === document.body, "
           "document.querySelectorAll('div')[0] === a, "
           "a.childNodes[0] === a.children[0])",
           "true true true true true true true\n");
    expect("properties survive when no script holds the wrapper",
           "document.getElementById('p').mine = 42; a = null;"
           "document.getElementById('u').lastChild.tag = 'li2';"
           "console.log(document.getElementById('p').mine, "
           "document.querySelectorAll('li')[1].tag)",
           "42 li2\n");
    expect("...also inside a detached tree",
           "function mk() { var s = document.createElement('span'); "
           "s.onclick = function () { console.log('span clicked') }; "
           "s.secret = 7; return s }"
           "var holder = document.createElement('div');"
           "holder.appendChild(document.createElement('b')).appendChild(mk());"
           "console.log(holder.firstChild.firstChild.secret);"
           "document.body.appendChild(holder); holder = null;"
           "document.querySelector('b > span').click()",
           "7\nspan clicked\n");
    expect("wrapper survives innerHTML replacing its parent's children",
           "var p = document.getElementById('p'), t = p.firstChild;"
           "p.keep = 'kept';"
           "document.getElementById('a').innerHTML = '<i>new</i>';"
           "console.log(p.parentNode, p.isConnected, p.tagName, p.keep, "
           "p.textContent, t.parentNode === p, t.data, "
           "document.getElementById('p'));"
           "p.textContent = 'changed'; p.setAttribute('k', 'v');"
           "document.body.appendChild(p);"
           "console.log(document.getElementById('p') === p, p.outerHTML, "
           "document.getElementById('a').innerHTML)",
           "null false P kept one true one null\n"
           "true <p id=\"p\" k=\"v\">changed</p> <i>new</i>\n");
    expect("same for textContent",
           "var u = document.getElementById('u'), li = u.firstChild;"
           "u.textContent = 'flat';"
           "console.log(li.parentNode, li.textContent, u.childNodes.length, "
           "u.firstChild.nodeType)",
           "null 1 1 3\n");

    /* wrapper freed, node kept by the host, then wrapped again */
    x = byid("x");
    expect("wrapper carries state while reachable",
           "var x = document.getElementById('x'); x.mark = 1;"
           "console.log(x.mark)", "1\n");
    check("slot set", pf_node_user(x) != NULL);
    expect("removed and dropped",
           "x.remove(); x = null; console.log('ok')", "ok\n");
    check("removed node is detached", pf_node_parent(x) == NULL);
    /* the host puts it back: scripts must get a fresh wrapper */
    check("host re-insert", pf_node_append_child(pf_dom_body(doc), x)
          == PF_DOM_OK);
    check("reclaim leaves a re-attached node alone",
          pf_jsdom_reclaim(page) == 0 || byid("x") == x);
    expect("re-wrapped after the wrapper was freed",
           "var x2 = document.getElementById('x');"
           "console.log(x2.mark, x2.textContent, x2.parentNode === "
           "document.body, x2 === document.getElementById('x'))",
           "undefined gone true true\n");

    /* garbage: detached trees no script can reach are freed by reclaim */
    expect("make garbage",
           "for (var i = 0; i < 50; i++) { var d = "
           "document.createElement('div'); d.innerHTML = '<p><b>x</b></p>'; "
           "d.firstChild.firstChild.zz = i }"
           "d = null; var keep = document.createElement('section');"
           "keep.innerHTML = '<em>e</em>'; var em = keep.firstChild; "
           "keep = null; document.getElementById('a').innerHTML = "
           "'<u>1</u><u>2</u>'; document.getElementById('a').innerHTML = '';"
           "console.log('ok')", "ok\n");
    {
        size_t n;
        ev("var junk = []; for (var j = 0; j < 20000; j++) junk.push({});"
           "junk = null;");    /* make the cycle collector run */
        n = pf_jsdom_reclaim(page);
        check("reclaim freed the unreachable trees", n >= 50);
    }
    expect("reachable detached tree untouched by reclaim",
           "console.log(em.tagName, em.parentNode.tagName, em.textContent, "
           "p.textContent)", "EM SECTION e changed\n");
    close_page();
}

static void test_mutation(void) {
    section("attributes and tree changes");
    open_page("<body><div id=a></div><input id=i type=checkbox value=v>"
              "<select id=s><option value=1>one<option value=2 selected>two"
              "</select><textarea id=t>hello</textarea>"
              "<a id=l href='../x/y.html?z#f'>link</a></body>");
    expect("attributes",
           "var a = document.getElementById('a');"
           "a.setAttribute('Data-Foo', 'bar'); a.title = 'T';"
           "console.log(a.getAttribute('data-foo'), a.hasAttribute('TITLE'), "
           "a.getAttribute('nope'), a.getAttributeNames().join(), "
           "a.attributes.length, a.attributes.title.value);"
           "a.removeAttribute('title'); console.log(a.hasAttribute('title'), "
           "a.outerHTML)",
           "bar true null id,data-foo,title 3 T\n"
           "false <div id=\"a\" data-foo=\"bar\"></div>\n");
    expect("bad names throw",
           "try { a.setAttribute('a b', 1) } catch (e) { console.log(e.name) }"
           "try { document.createElement('1x') } catch (e) "
           "{ console.log(e.name) }"
           "try { a.querySelector('[[') } catch (e) { console.log(e.name) }"
           "try { a.appendChild(document.body) } catch (e) "
           "{ console.log(e.name) }"
           "try { a.removeChild(document.body) } catch (e) "
           "{ console.log(e.name) }"
           "try { a.appendChild('text') } catch (e) { console.log(e.name) }",
           "InvalidCharacterError\nInvalidCharacterError\nSyntaxError\n"
           "HierarchyRequestError\nNotFoundError\nTypeError\n");
    expect("classList",
           "a.className = 'one two'; a.classList.add('three', 'one');"
           "a.classList.remove('two'); "
           "console.log(a.className, a.classList.contains('three'), "
           "a.classList.toggle('one'), a.classList.toggle('four'), "
           "a.classList.length, a.classList === a.classList, "
           "a.getAttribute('class'), a.classList.toggle('x', false))",
           "one three true false true 2 true three four false\n");
    expect("style",
           "a.style.color = 'red'; a.style.backgroundColor = 'blue';"
           "a.style.setProperty('margin-top', '4px');"
           "console.log(a.getAttribute('style'));"
           "a.style.color = ''; a.style.cssFloat = 'left';"
           "console.log(a.style.cssText, '|', a.style.backgroundColor, '|', "
           "a.style.getPropertyValue('margin-top'), '|', a.style.color, '|', "
           "a.style.length, a.style === a.style);"
           "a.setAttribute('style', 'display: none; top: 1px');"
           "console.log(a.style.display, a.style.top);"
           "a.style.display = 'block'; console.log(a.getAttribute('style'));"
           "a.style = 'width: 5px'; console.log(a.style.width, "
           "getComputedStyle(a).width, Object.keys(a.style).join())",
           "color: red; background-color: blue; margin-top: 4px;\n"
           "background-color: blue; margin-top: 4px; float: left; | blue | "
           "4px |  | 3 true\n"
           "none 1px\ndisplay: block; top: 1px;\n5px 5px width\n");
    expect("dataset",
           "a.dataset.userId = '7'; a.setAttribute('data-x-y', 'z');"
           "console.log(a.getAttribute('data-user-id'), a.dataset.xY, "
           "a.dataset.nope, 'userId' in a.dataset, "
           "Object.keys(a.dataset).join()); delete a.dataset.userId;"
           "console.log(a.hasAttribute('data-user-id'))",
           "7 z undefined true foo,userId,xY\nfalse\n");
    expect("create / append / insertBefore / replace / remove / clone",
           "a.removeAttribute('style'); a.removeAttribute('class');"
           "var p = document.createElement('P'), t = "
           "document.createTextNode('txt'), c = document.createComment('k');"
           "console.log(a.appendChild(p) === p, p.parentNode === a);"
           "p.appendChild(t); a.insertBefore(c, p); "
           "var f = document.createDocumentFragment(); "
           "f.appendChild(document.createElement('i')); "
           "f.appendChild(document.createElement('b')); "
           "var fi = f.firstChild; a.appendChild(f);"
           "console.log(a.innerHTML, f.childNodes.length, fi.parentNode === a);"
           "var s = document.createElement('s'); "
           "console.log(a.replaceChild(s, p) === p, p.parentNode, "
           "a.innerHTML);"
           "var cl = a.cloneNode(true), sh = a.cloneNode(false);"
           "console.log(cl !== a, cl.innerHTML === a.innerHTML, "
           "sh.childNodes.length, cl.parentNode, cl.id);"
           "s.remove(); a.removeChild(c); console.log(a.innerHTML);"
           "a.append('x', document.createElement('u')); a.prepend('y');"
           "a.lastChild.before('z'); a.firstChild.after(p); "
           "a.lastChild.replaceWith('w'); console.log(a.innerHTML);"
           "a.insertAdjacentHTML('beforeend', '<em>e</em>');"
           "a.insertAdjacentHTML('afterbegin', '<q>q</q>');"
           "console.log(a.innerHTML)",
           "true true\n<!--k--><p>txt</p><i></i><b></b> 0 true\n"
           "true null <!--k--><s></s><i></i><b></b>\n"
           "true true 0 null a\n<i></i><b></b>\n"
           "y<p>txt</p><i></i><b></b>xzw\n"
           "<q>q</q>y<p>txt</p><i></i><b></b>xzw<em>e</em>\n");
    expect("outerHTML setter and text nodes",
           "a.innerHTML = '<b id=o>x</b>tail'; var o = a.firstChild;"
           "o.outerHTML = '<i>1</i><i>2</i>'; "
           "a.lastChild.data = 'T&<'; a.lastChild.nodeValue += '!';"
           "console.log(a.innerHTML, o.parentNode, a.lastChild.length, "
           "a.textContent)",
           "<i>1</i><i>2</i>T&amp;&lt;! null 4 12T&<!\n");
    expect("lookup",
           "a.innerHTML = '<p class=\"k m\">1</p><p class=k>2</p>"
           "<div><p name=n>3</p></div>';"
           "console.log(a.getElementsByTagName('p').length, "
           "document.getElementsByClassName('k').length, "
           "a.getElementsByClassName('m k').length, "
           "document.getElementsByName('n')[0].textContent, "
           "a.querySelectorAll('div > p').length, "
           "a.querySelector('p.m').textContent, a.querySelector('h1'), "
           "a.firstChild.matches('.k.m'), a.lastChild.firstChild.closest"
           "('#a') === a, a.closest('p'), document.querySelectorAll('p')"
           ".forEach ? 'fe' : 'no')",
           "3 2 1 3 3 1 null true true null fe\n");
    expect("form controls are attribute-backed",
           "var i = document.getElementById('i'), s = "
           "document.getElementById('s'), t = document.getElementById('t');"
           "console.log(i.value, i.checked, i.type, s.value, s.selectedIndex, "
           "s.options.length, t.value, s.type);"
           "i.value = 'nv'; i.checked = true; s.value = '1'; t.value = 'bye';"
           "console.log(i.getAttribute('value'), i.hasAttribute('checked'), "
           "s.selectedIndex, s.options[0].selected, t.textContent, "
           "i.form, i.disabled); i.disabled = true; "
           "console.log(i.hasAttribute('disabled'))",
           "v false checkbox 2 1 2 hello select-one\n"
           "nv true 0 true bye null false\ntrue\n");
    expect("links resolve against the page URL",
           "var l = document.getElementById('l');"
           "console.log(l.href, l.pathname, l.search, l.hash, l.host, "
           "l.getAttribute('href'))",
           "http://example.com/x/y.html?z#f /x/y.html ?z #f example.com "
           "../x/y.html?z#f\n");
    expect("unicode round trip through the DOM",
           "a.textContent = 'caf\\u00e9 \\u65e5\\u672c \\ud83e\\udd8a';"
           "console.log(a.textContent.length, a.textContent === "
           "'caf\\u00e9 \\u65e5\\u672c \\ud83e\\udd8a', "
           "a.firstChild.data.charCodeAt(3), a.innerHTML.length)",
           "10 true 233 10\n");
    close_page();
}

static void test_events(void) {
    PfNode *link;
    section("events");
    open_page("<body><div id=outer><p id=mid><a id=link href='/next'>go"
              "<b id=inner>!</b></a></p></div>"
              "<button id=btn onclick=\"console.log('inline', this.id, "
              "event.type, typeof event.target, getAttribute('id'), "
              "title === '' )\">b</button>"
              "<a id=js href=\"javascript:console.log('js url ran')\">j</a>"
              "<input id=cb type=checkbox></body>");
    expect("capture, target, bubble order",
           "var log = [], ids = ['outer', 'mid', 'link', 'inner'];"
           "function L(tag) { return function (e) { log.push(tag + ':' + "
           "(e.currentTarget === window ? 'win' : e.currentTarget === "
           "document ? 'doc' : e.currentTarget.id) + e.eventPhase) } }"
           "ids.forEach(function (id) { var el = document.getElementById(id);"
           "el.addEventListener('click', L('c'), true);"
           "el.addEventListener('click', L('b'), false) });"
           "document.addEventListener('click', L('c'), true);"
           "document.addEventListener('click', L('b'));"
           "window.addEventListener('click', L('c'), { capture: true });"
           "window.addEventListener('click', L('b'));"
           "var e = new Event('click', { bubbles: true, cancelable: true });"
           "var r = document.getElementById('inner').dispatchEvent(e);"
           "console.log(log.join(' ')); console.log(r, e.target.id, "
           "e.currentTarget, e.eventPhase, e.defaultPrevented)",
           "c:win1 c:doc1 c:outer1 c:mid1 c:link1 c:inner2 b:inner2 b:link3 "
           "b:mid3 b:outer3 b:doc3 b:win3\ntrue inner null 0 false\n");
    expect("non-bubbling event stops at the target",
           "log = []; document.getElementById('inner').dispatchEvent("
           "new Event('click')); console.log(log.join(' '))",
           "c:win1 c:doc1 c:outer1 c:mid1 c:link1 c:inner2 b:inner2\n");
    expect("stopPropagation",
           "log = []; var mid = document.getElementById('mid');"
           "function stop(e) { e.stopPropagation() }"
           "mid.addEventListener('click', stop);"
           "document.getElementById('inner').dispatchEvent(new Event('click',"
           " { bubbles: true })); console.log(log.slice(6).join(' '));"
           "mid.removeEventListener('click', stop)",
           "b:inner2 b:link3 b:mid3\n");
    expect("stopImmediatePropagation, once, duplicates, removal",
           "var n = [], t = document.createElement('div');"
           "function f1() { n.push(1) } function f2(e) { n.push(2); "
           "e.stopImmediatePropagation() } function f3() { n.push(3) }"
           "t.addEventListener('x', f1); t.addEventListener('x', f1);"
           "t.addEventListener('x', f2, { once: true });"
           "t.addEventListener('x', f3);"
           "t.dispatchEvent(new Event('x')); t.dispatchEvent(new Event('x'));"
           "t.removeEventListener('x', f1); t.dispatchEvent(new Event('x'));"
           "console.log(n.join(''))",
           "12133\n");
    expect("handleEvent objects, CustomEvent, on-properties, return false",
           "var o = { handleEvent: function (e) { console.log('he', "
           "e.detail.k, this === o) } };"
           "t.addEventListener('cu', o);"
           "t.oncu = 1; t.onclick = function (e) { console.log('prop', "
           "this === t, e instanceof MouseEvent); return false };"
           "t.dispatchEvent(new CustomEvent('cu', { detail: { k: 5 } }));"
           "var ce = new MouseEvent('click', { cancelable: true, clientX: 3 });"
           "console.log(t.dispatchEvent(ce), ce.defaultPrevented, ce.clientX, "
           "typeof t.onclick, t.onmouseover, 'onclick' in t);"
           "t.onclick = null; console.log(t.dispatchEvent(new Event('click', "
           "{ cancelable: true })))",
           "he 5 true\nprop true true\nfalse true 3 function null true\n"
           "true\n");
    cap_reset();
    ev("t.addEventListener('boom', function () { throw new Error('bad') });"
       "t.addEventListener('boom', function () { console.log('after') });"
       "console.log(t.dispatchEvent(new Event('boom')))");
    check("a listener that throws is reported, the others still run",
          strncmp(cap, "Uncaught Error: bad\n    at <anonymous> (test.js:",
                  48) == 0 && strstr(cap, "\nafter\ntrue\n") != NULL);
    expect("createEvent / initEvent",
           "var le = document.createEvent('Event'); le.initEvent('legacy', "
           "true, true); t.addEventListener('legacy', function (e) { "
           "e.preventDefault() }); console.log(t.dispatchEvent(le), "
           "le.returnValue)", "false false\n");

    /* host clicks */
    link = byid("link");
    cap_reset();
    check("click on a link: default goes ahead", pf_jsdom_click(page,
          byid("inner")) == 1);
    check_str("  ...after the listeners ran in order", cap, "");
    ev("console.log(log.length > 12 ? 'dispatched' : 'not')");
    check_str("  ...and they did run", cap, "dispatched\n");
    ev("document.getElementById('link').addEventListener('click', "
       "function (e) { e.preventDefault(); console.log('prevented', "
       "e.isTrusted, e.target.id, e.button) })");
    cap_reset();
    check("preventDefault on a link click cancels the default",
          pf_jsdom_click(page, link) == 0);
    check_str("  ...handler saw a trusted click", cap, "prevented true link 0\n");
    check("host navigate was not called for host clicks",
          hostlog[0] == '\0');

    cap_reset();
    check("inline onclick: default goes ahead", pf_jsdom_click(page,
          byid("btn")) == 1);
    check_str("inline onclick attribute", cap,
              "inline btn click object btn true\n");
    cap_reset();
    ev("document.getElementById('btn').setAttribute('onclick', "
       "'console.log(\"second\"); return false')");
    check("changed inline handler returning false cancels",
          pf_jsdom_click(page, byid("btn")) == 0);
    check_str("  ...and is recompiled", cap, "second\n");
    cap_reset();
    ev("document.getElementById('btn').setAttribute('onclick', 'syntax(')");
    check("broken inline handler is reported, click survives",
          pf_jsdom_click(page, byid("btn")) == 1 &&
          strstr(cap, "Uncaught SyntaxError") != NULL);

    cap_reset();
    check("javascript: link runs and cancels the default",
          pf_jsdom_click(page, byid("js")) == 0);
    check_str("  ...output", cap, "js url ran\n");

    cap_reset();
    ev("var cb = document.getElementById('cb'); cb.onchange = function () "
       "{ console.log('change', cb.checked) }");
    pf_jsdom_click(page, byid("cb"));
    check("host click toggles a checkbox in the DOM",
          pf_attr_has(byid("cb"), "checked"));
    ev("cb.addEventListener('click', function (e) { e.preventDefault() })");
    pf_jsdom_click(page, byid("cb"));
    check("...and a cancelled click does not", pf_attr_has(byid("cb"),
          "checked"));
    check_str("  ...change fired once", cap, "change true\n");

    /* script-initiated click on a link navigates through the host */
    hostlog[0] = '\0';
    ev("var l2 = document.createElement('a'); l2.href = 'other.html';"
       "document.body.appendChild(l2); l2.click();");
    check_str("script click() on a link asks the host to navigate", hostlog,
              "navigate http://example.com/dir/other.html\n");

    cap_reset();
    check("plain host event", pf_jsdom_dispatch(page, NULL, "resize", 0) == 1);
    ev("window.onresize = function (e) { console.log('resized', e.type, "
       "this === window) }; window.addEventListener('keydown', function (e) "
       "{ e.preventDefault() })");
    pf_jsdom_dispatch(page, NULL, "resize", 0);
    check_str("window.onresize", cap, "resized resize true\n");
    check("cancelable host event", pf_jsdom_dispatch(page, byid("btn"),
          "keydown", PF_JSDOM_EV_BUBBLES | PF_JSDOM_EV_CANCELABLE) == 0);
    close_page();
}

static void test_runaway(void) {
    PfJsdomConfig c;
    double t0;
    section("limits");
    config(&c);
    c.max_ms = 150;
    open_cfg("<body><a id=l href='/x'>x</a><script>var after = 0;"
             "document.getElementById('l').addEventListener('click', "
             "function () { for (;;) {} });"
             "document.getElementById('l').addEventListener('click', "
             "function () { after++ });</script>"
             "<script>for (;;) {}</script>"
             "<script>console.log('script after the runaway one ran')</script>"
             "</body>", &c);
    t0 = pf_js_now_ms();
    pf_jsdom_run_scripts(page);
    check("runaway <script> is interrupted",
          strstr(cap, "exceeded the 150 ms time limit") != NULL &&
          pf_js_now_ms() - t0 < 1500.0);
    check("...and the next script still runs",
          strstr(cap, "script after the runaway one ran") != NULL);
    cap_reset();
    t0 = pf_js_now_ms();
    check("runaway click handler: click returns (default proceeds)",
          pf_jsdom_click(page, byid("l")) == 1);
    check("...interrupted in time", pf_js_now_ms() - t0 < 1500.0);
    check("...and reported", strstr(cap, "time limit") != NULL);
    expect("page still works afterwards",
           "console.log(after, 1 + 1)", "0 2\n");
    cap_reset();
    ev("setTimeout(function () { for (;;) {} }, 0);"
       "setTimeout(function () { console.log('later timer') }, 0)");
    drain();
    check("runaway timer is interrupted, later timer runs",
          strstr(cap, "time limit") != NULL &&
          strstr(cap, "later timer") != NULL);
    expect("deep recursion is a catchable error",
           "function r() { return r() + 1 } try { r() } catch (e) "
           "{ console.log(e instanceof Error) }", "true\n");
    close_page();

    /* 100,000 elements against a small heap */
    config(&c);
    c.mem_limit = 12u * 1024u * 1024u;
    c.max_ms = 20000;
    open_cfg("<body><div id=root></div></body>", &c);
    {
        int rc = ev("var root = document.getElementById('root'), all = [];"
                    "for (var i = 0; i < 100000; i++) { var d = "
                    "document.createElement('div'); d.textContent = 'n' + i; "
                    "root.appendChild(d); all.push(d) }"
                    "console.log('made', root.childNodes.length)");
        check("100k elements: finished or failed cleanly",
              (rc == PF_JS_OK && strcmp(cap, "made 100000\n") == 0) ||
              rc == PF_JS_NOMEM);
        printf("  (100k elements under a 12 MB heap: %s)\n",
               rc == PF_JS_OK ? "fits" : "out of memory, reported");
        cap_reset();
        rc = ev("all = null; root.textContent = ''; console.log('cleared')");
        check("...page object survives it", rc == PF_JS_OK ||
              rc == PF_JS_NOMEM);
    }
    close_page();

    /* Compiling on a nearly full heap: the engine's compiler crashes if
       an allocation fails half way, so the wrapper must not let it start
       (or fail) there. Fill the heap in small steps and compile a sizeable
       script at every fill level. */
    config(&c);
    c.mem_limit = 5u * 1024u * 1024u;
    open_cfg("<body></body>", &c);
    {
        static char big[40000];
        char step[400];
        int i;
        int ok = 0;
        int nomem = 0;
        int other = 0;
        size_t n = 0;
        for (i = 0; n + 120 < sizeof(big); i++) {
            n += (size_t)sprintf(&big[n], "function f%d(a, b) { var x = a + "
                    "b * %d; if (x > 3) { return 's%d' + x } return [x, a, "
                    "{ k: b }] }\n", i, i, i);
        }
        ev("var hog = []");
        for (i = 0; i < 400 && nomem < 40; i++) {
            int rc;
            sprintf(step, "hog.push(new Array(%d).join('x') + %d);"
                    "var s%d = document.createElement('script'); s%d.text = "
                    "'var q%d = [1, 2, 3]'; document.body.appendChild(s%d);"
                    "setTimeout('var t%d = 1', 0)",
                    20000 + i * 53, i, i, i, i, i, i);
            ev(step);
            pf_jsdom_pump(page);
            rc = pf_jsdom_eval(page, big, n, "big.js", NULL, 0);
            if (rc == PF_JS_OK) ok++;
            else if (rc == PF_JS_NOMEM) nomem++;
            else other++;
        }
        check("compiling on a filling heap: works, then fails cleanly",
              ok > 10 && nomem >= 40 && other == 0);
        printf("  (%d compiles ok, then %d refused with out-of-memory)\n",
               ok, nomem);
    }
    close_page();

    config(&c);
    c.mem_limit = 64u * 1024u * 1024u;
    c.max_ms = 20000;
    open_cfg("<body><div id=root></div></body>", &c);
    expect("100k elements with room: all there",
           "var root = document.getElementById('root');"
           "for (var i = 0; i < 100000; i++) root.appendChild("
           "document.createElement('span'));"
           "console.log(root.childNodes.length, root.lastChild.tagName, "
           "document.querySelectorAll('span').length)",
           "100000 SPAN 100000\n");
    close_page();
}

static void test_scripts(void) {
    section("script loading and order");
    open_page("<html><head>"
              "<script>var order = ['inline1:' + document.readyState + ':' + "
              "document.currentScript.id];"
              "document.addEventListener('DOMContentLoaded', function (e) { "
              "order.push('DCL:' + document.readyState) });"
              "window.addEventListener('load', function (e) { "
              "order.push('load:' + document.readyState + ':' + (e.target === "
              "window)) });"
              "document.onreadystatechange = function () { order.push('rs:' + "
              "document.readyState) };"
              "window.addEventListener('DOMContentLoaded', function () { "
              "order.push('DCL@window') })</script>"
              "<script src='defer.js' defer id=df></script>"
              "<script src='async.js' async></script>"
              "<script src='/lib/ext.js' id=ext onload=\"order.push("
              "'ext.onload')\"></script>"
              "<script type='application/json'>{\"not\": \"run\"}</script>"
              "<script type=module>order.push('module?!')</script>"
              "<script type='text/template'>order.push('template?!')</script>"
              "<script language='VBScript'>order.push('vb?!')</script>"
              "<script type='TEXT/JavaScript; charset=utf-8'>"
              "order.push('typed')</script>"
              "<script src='missing.js' onerror=\"order.push('missing.onerror')"
              "\"></script>"
              "<script>order.push('before throw'); throw new TypeError('boom')"
              "</script>"
              "<script>order.push('after throw')</script>"
              "<script><!--\norder.push('html comment');\n// --></script>"
              "<script>syntax error here (</script>"
              "</head><body onload=\"order.push('body.onload')\">"
              "<p id=w>before</p>"
              "<script id=wr>document.write('<b id=wb>wri'); "
              "document.write('tten</b><script>order.push(\"written script:\" "
              "+ document.getElementById(\"wb\").textContent)<\\/script>');"
              "document.writeln('<script src=\"w.js\"><\\/script>');"
              "order.push('writer done')</script>"
              "<script>order.push('after writer')</script>"
              "<p id=late>late</p>"
              "<script>order.push('sees later nodes:' + "
              "!!document.getElementById('tail'))</script>"
              "<script>var s = document.createElement('script'); s.text = "
              "'order.push(\"dynamic inline\")'; document.body.appendChild(s);"
              "order.push('after dynamic inline');"
              "var s2 = document.createElement('script'); s2.src = 'dyn.js';"
              "s2.onload = function () { order.push('dyn.onload') };"
              "document.head.appendChild(s2); order.push('queued dyn')</script>"
              "<div id=tail></div></body></html>");
    scripts[0].url = "http://example.com/dir/defer.js";
    scripts[0].body = "order.push('defer:' + document.readyState + ':' + "
                      "document.currentScript.id)";
    scripts[1].url = "http://example.com/dir/async.js";
    scripts[1].body = "order.push('async')";
    scripts[2].url = "http://example.com/lib/ext.js";
    scripts[2].body = "\xEF\xBB\xBForder.push('ext:' + "
                      "document.currentScript.getAttribute('src'))";
    scripts[3].url = "http://example.com/dir/w.js";
    scripts[3].body = "order.push('w.js')";
    scripts[4].url = "http://example.com/dir/dyn.js";
    scripts[4].body = "order.push('dyn.js:' + document.readyState)";
    nscripts = 5;
    {
        int n = pf_jsdom_run_scripts(page);
        check("scripts counted", n == 17);
        if (n != 17)
            printf("    ran %d\n", n);
    }
    check("fetched buffers released", releases == 5 && fetches == 6);
    check("throwing script reported", strstr(cap,
          "Uncaught TypeError: boom") != NULL);
    check("syntax error reported with position", strstr(cap,
          "Uncaught SyntaxError") != NULL && strstr(cap, "<inline script")
          != NULL);
    check("failed load reported", strstr(cap,
          "script not loaded: http://example.com/dir/missing.js") != NULL);
    cap_reset();
    ev("console.log(order.join('\\n'))");
    check_str("order of execution", cap,
              "inline1:loading:\n"
              "ext:/lib/ext.js\n"
              "ext.onload\n"
              "typed\n"
              "missing.onerror\n"
              "before throw\n"
              "after throw\n"
              "html comment\n"
              "writer done\n"
              "written script:written\n"
              "w.js\n"
              "after writer\n"
              "sees later nodes:true\n"
              "dynamic inline\n"
              "after dynamic inline\n"
              "queued dyn\n"
              "defer:loading:df\n"
              "rs:interactive\n"
              "DCL:interactive\n"
              "DCL@window\n"
              "async\n"
              "dyn.js:interactive\n"
              "dyn.onload\n"
              "rs:complete\n"
              "body.onload\n"
              "load:complete:true\n");
    expect("document.write output sits right after its script",
           "var wr = document.getElementById('wr');"
           "console.log(wr.nextSibling.outerHTML, "
           "wr.nextSibling.nextSibling.tagName, document.currentScript, "
           "document.readyState)",
           "<b id=\"wb\">written</b> SCRIPT null complete\n");
    expect("document.write after load is refused",
           "document.write('<p id=never>x</p>');"
           "console.log(document.getElementById('never'))",
           "document.write() ignored: the page has finished loading\nnull\n");
    check("run_scripts only once", pf_jsdom_run_scripts(page) == 0);

    /* scripts added after load run at the next pump / inline at once */
    scripts[5].url = "http://example.com/dir/later.js";
    scripts[5].body = "console.log('later.js ran')";
    nscripts = 6;
    expect("script added after load: inline runs at once",
           "var a = document.createElement('script');"
           "a.textContent = 'console.log(\"inline now\")';"
           "document.body.appendChild(a); console.log('next');"
           "var b = document.createElement('script');"
           "document.body.appendChild(b); b.src = 'later.js';"
           "b.onload = function () { console.log('later onload') };"
           "var c = document.createElement('div');"
           "c.innerHTML = '<script>console.log(\"innerHTML script?!\")"
           "<\\/script>'; document.body.appendChild(c);",
           "inline now\nnext\nlater.js ran\nlater onload\n");
    expect("a script element runs only once",
           "document.head.appendChild(a); console.log('moved')", "moved\n");
    cap_reset();
    ev("var bad = document.createElement('script'); bad.text = "
       "'throw new Error(\"inner\")'; document.body.appendChild(bad);"
       "console.log('inserter goes on')");
    check("an error in an inserted script does not unwind the inserter",
          strncmp(cap, "Uncaught Error: inner\n    at <eval> (<inserted "
                  "script>:1:", 55) == 0 &&
          strstr(cap, "\ninserter goes on\n") != NULL);
    close_page();

    open_page("<body><script>window.onerror = function (m, f) { "
              "console.log('onerror:', m.split('\\n')[0], f); return true };"
              "window.addEventListener('error', function () { "
              "console.log('never: onerror returned true') })</script>"
              "<script>nope()</script></body>");
    pf_jsdom_run_scripts(page);
    check("window.onerror gets script errors", strstr(cap,
          "onerror: ReferenceError: 'nope' is not defined <inline script 2>")
          != NULL && strstr(cap, "never") == NULL);
    close_page();
}

static void test_timers(void) {
    section("timers and the pump");
    open_page("<body><div id=a></div></body>");
    pf_jsdom_run_scripts(page);
    check("nothing pending on an idle page", pf_jsdom_next_delay(page) < 0.0);
    changed_calls = 0;
    ev("var a = document.getElementById('a'), n = 0;"
       "setTimeout(function () { a.textContent = 't1'; a.className = 'c'; "
       "a.setAttribute('x', 1); console.log('t1') }, 0);"
       "setTimeout(function () { console.log('t2', a.textContent) }, 5);"
       "var iv = setInterval(function () { n++; if (n === 3) { "
       "clearInterval(iv); console.log('interval done') } }, 4);"
       "requestAnimationFrame(function (t) { console.log('raf', typeof t) });"
       "Promise.resolve().then(function () { console.log('micro') });"
       "console.log('sync')");
    check("no change yet: one changed() per call at most",
          changed_calls == 0);
    check("timer pending", pf_jsdom_next_delay(page) >= 0.0);
    drain();
    check_str("timer / microtask order", cap,
              "sync\nmicro\nt1\nt2 t1\ninterval done\nraf number\n");
    check("many changes in one pump coalesce to one callback",
          changed_calls == 1);
    check("dirty flag polls too", pf_jsdom_take_dirty(page) == 1 &&
          pf_jsdom_take_dirty(page) == 0);
    check("all timers finished", pf_jsdom_next_delay(page) < 0.0);
    changed_calls = 0;
    ev("console.log(a.textContent); a.setAttribute('x', 1)");
    check("reads and same-value writes do not mark the page changed",
          changed_calls == 0 && pf_jsdom_take_dirty(page) == 0);
    ev("a.style.color = 'red'");
    check("a style change does", changed_calls == 1);
    close_page();
}

static void test_net(void) {
    PfJsdomConfig c;
    section("XMLHttpRequest and fetch");
    open_page("<body></body>");
    pf_jsdom_run_scripts(page);
    ev("var x = new XMLHttpRequest(), states = [];"
       "x.onreadystatechange = function () { states.push(x.readyState) };"
       "x.onload = function () { console.log('load', x.status, x.statusText, "
       "x.responseText, x.getResponseHeader('content-TYPE'), "
       "x.getResponseHeader('nope'), states.join(''), x.readyState === "
       "XMLHttpRequest.DONE) };"
       "x.addEventListener('loadend', function (e) { console.log('loadend', "
       "e.type, this === x) });"
       "x.open('post', 'api/echo?a=1#frag');"
       "x.setRequestHeader('X-Test', 'yes');"
       "x.setRequestHeader('Content-Type', 'application/json');"
       "x.send('{\"k\":1}'); console.log('sent', x.readyState)");
    check_str("send is asynchronous", cap, "sent 1\n");
    check("host got one request", nreq == 1 &&
          pf_jsdom_net_pending(page) == 1);
    check_str("  method", reqs[0].method, "POST");
    check_str("  url resolved, fragment dropped", reqs[0].url,
              "http://example.com/dir/api/echo?a=1");
    check_str("  headers", reqs[0].headers,
              "X-Test: yes\r\nContent-Type: application/json\r\n");
    check_str("  body", reqs[0].body, "{\"k\":1}");
    check_str("  origin", reqs[0].origin, "http://example.com");
    check("  same origin", reqs[0].same_origin == 1);
    check("nothing to do until the host answers",
          pf_jsdom_next_delay(page) < 0.0);
    cap_reset();
    pf_jsdom_net_done(page, reqs[0].id, 200,
                      "Content-Type: text/plain\r\nX-A: 1\r\n", "hello", 5,
                      NULL);
    check("answer queued, not delivered inside net_done", cap[0] == '\0' &&
          pf_jsdom_next_delay(page) == 0.0);
    pf_jsdom_pump(page);
    check_str("XHR result", cap,
              "load 200 OK hello text/plain null 1234 true\n"
              "loadend loadend true\n");
    check("request finished", pf_jsdom_net_pending(page) == 0);

    /* errors, abort, cross-origin */
    cap_reset();
    nreq = 0;
    ev("function req(url, tag) { var r = new XMLHttpRequest(); "
       "r.open('GET', url); r.onerror = function () { console.log(tag, "
       "'error', r.status) }; r.onabort = function () { console.log(tag, "
       "'abort') }; r.onload = function () { console.log(tag, 'load', "
       "r.status, r.responseType === 'json' ? JSON.stringify(r.response) : "
       "r.responseText) }; return r }"
       "var r1 = req('fail', 'r1'); r1.send();"
       "var r2 = req('abort', 'r2'); r2.send(); r2.abort();"
       "var r3 = req('http://other.example/x', 'r3'); r3.send();"
       "var r4 = req('/404', 'r4'); r4.send();"
       "var r5 = req('j', 'r5'); r5.responseType = 'json'; r5.send();"
       "try { new XMLHttpRequest().open('GET', 'x', false) } catch (e) "
       "{ console.log(e.name) }"
       "try { new XMLHttpRequest().send() } catch (e) { console.log(e.name) }");
    check("cross-origin request never reaches the host", nreq == 4);
    check("aborted request was cancelled at the host", reqs[1].cancelled == 1);
    pf_jsdom_net_done(page, reqs[0].id, 0, NULL, NULL, 0, "connection refused");
    pf_jsdom_net_done(page, reqs[1].id, 200, NULL, "late", 4, NULL);
    pf_jsdom_net_done(page, reqs[3].id, 200, NULL, "{\"a\":[1,2]}", 11, NULL);
    pf_jsdom_net_done(page, reqs[2].id, 404, NULL, "nf", 2, NULL);
    pf_jsdom_net_done(page, 9999, 200, NULL, "x", 1, NULL);
    drain();
    check_str("error / abort / cross-origin / 404 / json", cap,
              "r2 abort\nInvalidAccessError\nInvalidStateError\n"
              "r1 error 0\nr5 load 200 {\"a\":[1,2]}\nr4 load 404 nf\n"
              "r3 error 0\n");

    /* fetch */
    cap_reset();
    nreq = 0;
    ev("fetch('data.json', { headers: { Accept: 'application/json' } })"
       ".then(function (r) { console.log('resp', r.ok, r.status, "
       "r.headers.get('Content-Type'), r.url); return r.json() })"
       ".then(function (j) { console.log('json', j.items.length, j.items[1]) "
       "});"
       "fetch('/missing').then(function (r) { console.log('404', r.ok, "
       "r.status); return r.text() }).then(function (t) { console.log(t) });"
       "fetch('/down').catch(function (e) { console.log('rejected', "
       "e instanceof TypeError) });"
       "fetch('https://evil.example/').catch(function (e) { "
       "console.log('cross', e.message) });"
       "fetch('/post', { method: 'POST', body: new URLSearchParams({ a: "
       "'1 2', b: '&' }) }).then(function (r) { return r.text() })"
       ".then(function (t) { console.log('posted', t) })");
    check("fetch: four requests at the host", nreq == 4);
    check_str("  accept header", reqs[0].headers,
              "accept: application/json\r\n");
    check_str("  POST body", reqs[3].body, "a=1+2&b=%26");
    check("  POST content type", strstr(reqs[3].headers,
          "application/x-www-form-urlencoded") != NULL);
    pf_jsdom_net_done(page, reqs[0].id, 200,
                      "Content-Type: application/json\r\n",
                      "{\"items\":[\"a\",\"b\",\"c\"]}", 23, NULL);
    pf_jsdom_net_done(page, reqs[1].id, 404, "", "gone", 4, NULL);
    pf_jsdom_net_done(page, reqs[2].id, 0, NULL, NULL, 0, "timeout");
    pf_jsdom_net_done(page, reqs[3].id, 200, NULL, "ok", 2, NULL);
    drain();
    check_str("fetch results", cap,
              "resp true 200 application/json "
              "http://example.com/dir/data.json\njson 3 b\n"
              "404 false 404\ngone\nrejected true\nposted ok\n"
              "cross fetch failed: cross-origin request blocked\n");

    /* a host that answers from inside the callback */
    cap_reset();
    sync_page = page;
    ev("fetch('now').then(function (r) { return r.text() }).then(function "
       "(t) { console.log('got', t) }); console.log('still async')");
    drain();
    sync_page = NULL;
    check_str("net_done from inside net_request", cap,
              "still async\ngot sync!\n");
    close_page();

    /* cross-origin allowed by the host */
    config(&c);
    c.flags = PF_JSDOM_ALLOW_CROSS_ORIGIN;
    open_cfg("<body></body>", &c);
    ev("fetch('http://other.example/api').then(function (r) { "
       "console.log('cors', r.status) })");
    check("cross-origin passed to the host when allowed", nreq == 1 &&
          reqs[0].same_origin == 0);
    pf_jsdom_net_done(page, reqs[0].id, 204, NULL, NULL, 0, NULL);
    drain();
    check_str("  ...and answered", cap, "cors 204\n");
    close_page();

    /* no network callback at all */
    config(&c);
    c.host.net_request = NULL;
    open_cfg("<body></body>", &c);
    ev("fetch('x').catch(function (e) { console.log(e.message) })");
    drain();
    check_str("no net_request callback: fetch rejects", cap,
              "fetch failed: no network\n");
    close_page();
}

static void test_window(void) {
    section("location, storage, cookies, dialogs");
    open_page("<body></body>");
    expect("location",
           "console.log(location.href, location.protocol, location.host, "
           "location.hostname, location.port, location.pathname, "
           "location.search, location.hash, location.origin, "
           "String(location), document.URL, document.domain, "
           "window.location === document.location)",
           BASE " http: example.com example.com  /dir/page.html ?q=1 #top "
           "http://example.com " BASE " " BASE " example.com true\n");
    ev("location.href = 'next.html'; location.assign('/abs?x'); "
       "location.replace('//cdn.example/p'); location = 'https://s.example/';"
       "window.location.pathname = '/other'; location.reload();"
       "history.back(); history.go(2); window.open('popup.html')");
    check_str("navigation goes to the host", hostlog,
              "navigate http://example.com/dir/next.html\n"
              "navigate http://example.com/abs?x\n"
              "replace http://cdn.example/p\n"
              "navigate https://s.example/\n"
              "navigate http://example.com/other?q=1#top\n"
              "replace " BASE "\n"
              "history -1\nhistory 2\n"
              "navigate http://example.com/dir/popup.html\n");
    hostlog[0] = '\0';
    cap_reset();
    ev("window.onhashchange = function (e) { console.log('hash', "
       "location.hash, e.newURL) }; location.hash = 'sec2'");
    drain();
    ev("history.pushState({ a: 1 }, '', '/pushed'); "
       "console.log(location.pathname, history.state.a)");
    check_str("hash change and pushState stay on the page", cap,
              "hash #sec2 http://example.com/dir/page.html?q=1#sec2\n"
              "/pushed 1\n");
    check("  ...no navigation", hostlog[0] == '\0');
    expect("URL and URLSearchParams",
           "var u = new URL('../a/./b/../c?x=1&y=two%20words#h', "
           "'http://h.example:8080/p/q/r');"
           "console.log(u.href, u.port, u.searchParams.get('y'), u.origin);"
           "u.searchParams.append('z', 'a&b'); u.hash = ''; "
           "console.log(String(u));"
           "console.log(new URL('HTTP://EXAMPLE.com:80/%7Efoo').href, "
           "new URL('mailto:a@b').protocol);"
           "try { new URL('nope') } catch (e) { console.log(e.name) }",
           "http://h.example:8080/p/a/c?x=1&y=two%20words#h 8080 two words "
           "http://h.example:8080\n"
           "http://h.example:8080/p/a/c?x=1&y=two+words&z=a%26b\n"
           "http://example.com/%7Efoo mailto:\nTypeError\n");

    /* storage */
    strcpy(storage[0], "{\"saved\":\"before\",\"n\":\"1\"}");
    expect("localStorage loads once from the host, saves once per run",
           "console.log(localStorage.getItem('saved'), localStorage.n, "
           "localStorage.length, localStorage.getItem('none'));"
           "localStorage.setItem('k', 5); localStorage.other = 'o';"
           "localStorage.removeItem('n'); delete localStorage.saved;"
           "console.log(localStorage.k, typeof localStorage.k, "
           "localStorage.length, Object.keys(localStorage).join(), "
           "localStorage.key(0), 'k' in localStorage)",
           "before 1 2 null\n5 string 2 k,other k true\n");
    check("  one load, one save", storage_loads == 1 && storage_saves == 1);
    check_str("  saved data", storage[0], "{\"k\":\"5\",\"other\":\"o\"}");
    expect("sessionStorage is separate",
           "sessionStorage.setItem('s', '1'); "
           "console.log(sessionStorage.length, localStorage.getItem('s'));"
           "localStorage.clear(); console.log(localStorage.length)",
           "1 null\n0\n");
    check_str("  session saved under its own kind", storage[1],
              "{\"s\":\"1\"}");
    check_str("  local cleared", storage[0], "{}");
    expect("storage quota",
           "try { localStorage.setItem('big', new Array(6 * 1024 * 1024)"
           ".join('x')) } catch (e) { console.log(e.name) }",
           "QuotaExceededError\n");

    expect("cookies",
           "console.log(JSON.stringify(document.cookie));"
           "document.cookie = 'a=1; path=/'; document.cookie = 'b=2';"
           "console.log(document.cookie)", "\"\"\na=1; b=2\n");

    hostlog[0] = '\0';
    confirm_answer = 0;
    expect("alert / confirm / prompt",
           "alert('hi'); alert(); console.log(confirm('sure?'), "
           "prompt('name?', 'def'), prompt('q', 'cancel'))",
           "false typed null\n");
    check_str("  host saw them", hostlog,
              "alert hi\nalert \nconfirm sure?\nprompt name?\nprompt q\n");
    close_page();

    /* everything optional: a page with no host at all */
    host_reset();
    doc = pf_dom_parse("<body><script>var ok = 1</script></body>", 40, NULL);
    page = pf_jsdom_new(doc, NULL, NULL);
    check("page with no config", page != NULL &&
          pf_jsdom_run_scripts(page) == 1);
    {
        char err[256];
        const char *src =
            "alert(1); if (confirm('x') !== false || prompt('y') !== null) "
            "throw new Error('defaults'); localStorage.a = 1; "
            "document.cookie = 'a=1'; location.href = 'x'; "
            "if (location.href !== 'about:blank' || document.cookie !== '' "
            "|| localStorage.a !== '1' || navigator.userAgent !== "
            "'PocketFox') throw new Error('values'); document.body.click();";
        int rc = pf_jsdom_eval(page, src, strlen(src), "t", err, sizeof(err));
        check("host-less defaults", rc == PF_JS_OK);
        if (rc != PF_JS_OK)
            printf("    %s\n", err);
    }
    close_page();
}

static void test_free(void) {
    PfJsdomConfig c;
    int i;
    section("freeing a page in the middle of things");
    open_page("<body><div id=a></div><script>"
              "setInterval(function () { document.getElementById('a')"
              ".textContent += '.' }, 1);"
              "setTimeout(function () {}, 100000);"
              "var x = new XMLHttpRequest(); x.open('GET', 'slow'); x.send();"
              "fetch('slow2').then(function () {});"
              "var keep = []; for (var i = 0; i < 200; i++) { var d = "
              "document.createElement('div'); d.innerHTML = '<p>x</p>'; "
              "d.firstChild.addEventListener('click', function () {}); "
              "keep.push(d.firstChild) }"
              "var cyc = document.createElement('i'); cyc.self = cyc;"
              "document.body.onclick = function () { return cyc };"
              "localStorage.setItem('pending', 'save');"
              "</script></body>");
    pf_jsdom_run_scripts(page);
    {
        double until = pf_js_now_ms() + 12.0;   /* let the interval tick */
        while (pf_js_now_ms() < until)
            ;
    }
    pf_jsdom_pump(page);
    check("requests in flight", nreq == 2 && pf_jsdom_net_pending(page) == 2);
    pf_jsdom_net_done(page, reqs[0].id, 200, NULL, "undelivered", 11, NULL);
    pf_jsdom_free(page);
    check("in-flight request cancelled at the host on free",
          reqs[1].cancelled == 1);
    check("answered-but-undelivered one is not cancelled",
          reqs[0].cancelled == 0);
    check("every wrapper slot cleared",
          pf_node_user(pf_dom_body(doc)) == NULL &&
          pf_node_user(byid("a")) == NULL &&
          pf_node_user(pf_dom_document(doc)) == NULL);
    /* the document is still good: attach a second page to it */
    config(&c);
    page = pf_jsdom_new(doc, BASE, &c);
    check("a new page on the same document", page != NULL);
    expect("...sees the tree the first one left",
           "console.log(document.getElementById('a').textContent.length > 0, "
           "typeof keep, document.body.onclick)", "true undefined null\n");
    close_page();

    /* free without ever running anything, and free during load phases */
    open_page("<body><script>setTimeout(function () {}, 5)</script></body>");
    close_page();
    for (i = 0; i < 3; i++) {
        open_page("<body><p id=p>x</p><script>var p = "
                  "document.getElementById('p'); p.remove(); "
                  "var t = setTimeout(function () { p.textContent = 'y' }, 0);"
                  "</script></body>");
        if (i > 0)
            pf_jsdom_run_scripts(page);
        if (i > 1) {
            pf_jsdom_pump(page);
            pf_jsdom_reclaim(page);
        }
        close_page();
    }
    passes++;                       /* got here without ASan complaining */

    /* calls from inside a callback are refused, not re-entered */
    open_page("<body><script>fetch('a').then(function (r) { return r.text() })"
              ".then(function (t) { console.log(t) })</script></body>");
    sync_page = page;
    pf_jsdom_run_scripts(page);
    drain();
    check_str("re-entrancy guard", cap, "sync!\n");
    close_page();
}

/* Random tree surgery: wrappers, their links and the reclaim list must
 * stay consistent whatever order nodes are moved, dropped and collected. */
static void test_churn(void) {
    int round;
    size_t freed = 0;
    section("wrapper churn");
    open_page("<body><div id=root></div></body>");
    ev("var seed = 12345; function rnd(n) { seed = (seed * 1103515245 + "
       "12345) & 0x7fffffff; return (seed >> 8) % n }"
       "var root = document.getElementById('root'), serial = 0, bad = 0;"
       "function mk() { var tags = ['div', 'p', 'span', 'ul']; var e = "
       "document.createElement(tags[rnd(4)]); e.tagNo = ++serial; "
       "e.setAttribute('n', serial); e.setAttribute('m', 1); return e }"
       "function pick(pool) { return pool[rnd(pool.length)] }"
       "function verify(n) { if (n.nodeType === 1 && n.hasAttribute('m') && "
       "n.tagNo !== +n.getAttribute('n')) bad++; for (var c = n.firstChild; c; c = "
       "c.nextSibling) { if (c.parentNode !== n) bad++; verify(c) } }");
    for (round = 0; round < 6; round++) {
        ev("var pool = [root];"
           "for (var i = 0; i < 400; i++) { var op = rnd(10), a = pick(pool), "
           "b = pick(pool), e;"
           " try {"
           "  if (op < 4) { e = mk(); a.appendChild(e); if (rnd(3)) "
           "pool.push(e) }"
           "  else if (op === 4) { if (b !== root) a.insertBefore(b, "
           "a.firstChild) }"
           "  else if (op === 5) { if (a !== root) a.remove() }"
           "  else if (op === 6) { a.innerHTML = '<b n=x><i n=y>t</i></b>"
           "<u n=z></u>'; a.firstChild.firstChild.tagNo = 'y'; }"
           "  else if (op === 7) { var f = document.createDocumentFragment();"
           "   while (b.firstChild && rnd(4)) f.appendChild(b.firstChild);"
           "   a.appendChild(f) }"
           "  else if (op === 8) { if (a.firstChild && b !== root) "
           "a.replaceChild(b, a.firstChild) }"
           "  else { e = a.cloneNode(true); e.removeAttribute('m'); "
           "e.querySelectorAll('[m]').forEach(function (x) { "
           "x.removeAttribute('m') }); "
           "if (a.parentNode && a !== root) a.parentNode.insertBefore(e, a) }"
           " } catch (x) { if (x.name !== 'HierarchyRequestError' && "
           "x.name !== 'NotFoundError') throw x }"
           " if (pool.length > 60) pool.splice(1 + rnd(pool.length - 1), 1);"
           "}"
           "pool.forEach(function (n) { while (n.parentNode) n = n.parentNode;"
           " verify(n) }); verify(root); pool = null; a = b = e = null;"
           "var junk = []; for (var j = 0; j < 30000; j++) junk.push([j]);"
           "junk = null;");
        freed += pf_jsdom_reclaim(page);
    }
    expect("expandos and links consistent after 2400 random operations",
           "verify(root); console.log(bad, serial > 500, "
           "root.querySelectorAll('*').length > 0)", "0 true true\n");
    check("unreachable subtrees were reclaimed", freed > 20);
    printf("  (%lu subtrees reclaimed)\n", (unsigned long)freed);
    ev("root.innerHTML = ''");
    close_page();
}

/* ---- regression tests for the review findings ------------------------- */

/* Run one fetch and return what it logged ("ok" or the error text). */
static const char *fetch_result(const char *url) {
    static char src[600];
    int before = nreq;
    sprintf(src, "fetch('%.300s').then(function () { console.log('ok') }, "
                 "function (e) { console.log(e.message) })", url);
    cap_reset();
    ev(src);
    if (nreq > before)
        pf_jsdom_net_done(page, reqs[nreq - 1].id, 200, NULL, "x", 1, NULL);
    drain();
    return cap;
}

static void test_origin_is_decided_in_c(void) {
    PfJsdomConfig c;
    static const char *const bad[] = {
        "http://example.com\\\\@evil.example/",   /* the reported case */
        "http://example.com\\\\.evil.example/",
        "http://user:pw@evil.example/",
        "http://@evil.example/",
        "http://evil.example:99999/",
        "http://evil.example:0/",
        "http://evil.example:8a/",
        "http://evil.example:-1/",
        "http:///nohost",
        "http://:80/",
        "http://evil.example%2e/",
        "http://evil .example/",
        "http://evil.example\\x7f/",
        "http://evil.ex\\u00e4mple/",
        "http://[::1/",
        "http://[zz]/",
        NULL
    };
    int i;
    section("review 1: same-origin is decided in C on a canonical URL");
    base_url = "http://evil.example/";
    open_page("<body></body>");
    for (i = 0; bad[i] != NULL; i++) {
        const char *r = fetch_result(bad[i]);
        if (strcmp(r, "fetch failed: invalid URL\n") != 0 || nreq != 0) {
            printf("  FAIL: malformed URL not refused: %s -> %s", bad[i], r);
            fails++;
        } else {
            passes++;
        }
    }
    check_str("other host is cross-origin",
              fetch_result("http://example.com/"),
              "fetch failed: cross-origin request blocked\n");
    check_str("other port is cross-origin",
              fetch_result("http://evil.example:8080/"),
              "fetch failed: cross-origin request blocked\n");
    check_str("other scheme is cross-origin",
              fetch_result("https://evil.example/"),
              "fetch failed: cross-origin request blocked\n");
    check_str("ftp is refused", fetch_result("ftp://evil.example/x"),
              "fetch failed: unsupported URL scheme\n");
    check_str("data: is refused", fetch_result("data:text/plain,hi"),
              "fetch failed: unsupported URL scheme\n");
    check_str("file: from an http page is refused",
              fetch_result("file:///etc/passwd"),
              "fetch failed: file access blocked\n");
    check("none of those reached the host", nreq == 0);

    check_str("odd but same-origin spelling is accepted",
              fetch_result("HTTP://EVIL.Example:80/a b\\\\c?q=\\u00e9 1#frag"),
              "ok\n");
    check("  ...one request", nreq == 1 && reqs[0].same_origin == 1);
    check_str("  ...and the host gets the canonical URL", reqs[0].url,
              "http://evil.example/a%20b%5Cc?q=%C3%A9%201");
    check_str("  ...and the canonical origin", reqs[0].origin,
              "http://evil.example");
    nreq = 0;
    check_str("explicit default port and empty port are the same origin",
              fetch_result("http://evil.example:/p"), "ok\n");
    check_str("  ...canonical", reqs[0].url, "http://evil.example/p");
    nreq = 0;
    cap_reset();
    ev("var x = new XMLHttpRequest(); x.open('GET', "
       "'http://example.com\\\\@evil.example/'); x.onerror = function () { "
       "console.log('xhr error', x.status) }; x.send()");
    drain();
    check_str("XMLHttpRequest takes the same path", cap, "xhr error 0\n");
    check("  ...host not called", nreq == 0);
    close_page();

    /* a page whose own URL is odd still gets a canonical origin */
    base_url = "HTTP://Example.COM:80/dir/";
    open_page("<body></body>");
    check_str("page origin is canonicalized too",
              fetch_result("http://example.com/x"), "ok\n");
    check_str("  ...origin", reqs[0].origin, "http://example.com");
    ev("localStorage.setItem('a', '1')");
    check_str("  ...storage is keyed by the C origin", storage_origin,
              "http://example.com");
    close_page();

    /* with cross-origin allowed, malformed URLs are still refused */
    config(&c);
    c.flags = PF_JSDOM_ALLOW_CROSS_ORIGIN;
    base_url = "http://evil.example/";
    open_cfg("<body></body>", &c);
    check_str("ALLOW_CROSS_ORIGIN does not let malformed URLs through",
              fetch_result("http://example.com\\\\@evil.example/"),
              "fetch failed: invalid URL\n");
    check_str("  ...a clean cross-origin URL passes, marked as such",
              fetch_result("http://Example.com:80"), "ok\n");
    check("  ...same_origin 0", nreq == 1 && reqs[0].same_origin == 0);
    check_str("  ...canonical", reqs[0].url, "http://example.com/");
    check_str("  ...file: still blocked for an http page",
              fetch_result("file:///etc/passwd"),
              "fetch failed: file access blocked\n");
    close_page();

    /* script URLs go through the same check */
    open_page("<body><script src='file:///tmp/x.js'></script>"
              "<script src='http://example.com\\@evil.example/x.js'></script>"
              "<script src='data:text/javascript,1'></script>"
              "<script src='HTTP://CDN.Example:80/lib.js'></script></body>");
    scripts[0].url = "http://cdn.example/lib.js";
    scripts[0].body = "console.log('cdn lib ran')";
    nscripts = 1;
    pf_jsdom_run_scripts(page);
    check("bad script URLs never reach fetch_script", fetches == 1);
    check("  ...the good one arrives canonical and runs",
          strstr(cap, "cdn lib ran") != NULL);
    check("  ...refusals are reported",
          strstr(cap, "script URL refused: file:///tmp/x.js") != NULL);
    close_page();
    base_url = BASE;
}

/* Second Codex pass: numeric hosts, navigation, file: scripts. */
static void test_review_pass2(void) {
    static const char *const numeric[] = {
        "http://2130706433/", "http://0x7f000001/", "http://0177.0.0.1/",
        "http://127.1/", "http://1.2.3/", "http://256.1.1.1/",
        "http://1.2.3.4.5/", "http://01.2.3.4/", "http://[0:0:0:0:0:0:0:1]/",
        "http://[::0001]/", "http://example.0x10/", "http://a.b.123/", NULL
    };
    int i;
    section("review pass 2: one spelling per host, navigation checked in C");
    base_url = "http://127.0.0.1/";
    open_page("<body></body>");
    for (i = 0; numeric[i] != NULL; i++) {
        const char *r = fetch_result(numeric[i]);
        if (strcmp(r, "fetch failed: invalid URL\n") != 0 || nreq != 0) {
            printf("  FAIL: non-canonical numeric host not refused: %s -> %s", numeric[i], r);
            fails++;
        } else {
            passes++;
        }
    }
    check_str("canonical dotted quad is same-origin",
              fetch_result("http://127.0.0.1/x"), "ok\n");
    check("  ...host asked once", nreq == 1 && reqs[0].same_origin == 1);
    nreq = 0;
    check_str("canonical IPv6 is accepted (and cross-origin)",
              fetch_result("http://[::1]/"),
              "fetch failed: cross-origin request blocked\n");
    check_str("a name ending in letters is not an address",
              fetch_result("http://127.0.0.1.example/"),
              "fetch failed: cross-origin request blocked\n");
    check("none reached the host", nreq == 0);
    close_page();

    base_url = "http://evil.example/dir/page.html";
    open_page("<body></body>");
    hostlog[0] = '\0';
    ev("location.href = 'http://example.com\\\\@evil.example/'");
    drain();
    check("backslash/userinfo navigation is refused", hostlog[0] == '\0');
    ev("location.href = 'http://2130706433/'");
    drain();
    check("numeric-host navigation is refused", hostlog[0] == '\0');
    ev("location.href = 'file:///etc/passwd'");
    drain();
    check("file: navigation from http is refused", hostlog[0] == '\0');
    ev("location.href = 'HTTP://Example.COM:80/a b'");
    drain();
    check_str("navigation gets the canonical URL", hostlog,
              "navigate http://example.com/a%20b\n");
    hostlog[0] = '\0';
    ev("location.assign('other.html')");
    drain();
    check_str("relative navigation still resolves", hostlog,
              "navigate http://evil.example/dir/other.html\n");
    hostlog[0] = '\0';
    ev("location.href = 'http://example.com/x#Section 2'");
    drain();
    check_str("navigation keeps the fragment", hostlog,
              "navigate http://example.com/x#Section%202\n");
    close_page();
    base_url = BASE;
}

static void test_file_origin(void) {
    PfJsdomConfig c;
    section("review 2: file: pages have an opaque origin");
    base_url = "file:///home/user/page.html";
    open_page("<body><script src='lib.js'></script></body>");
    scripts[0].url = "file:///home/user/lib.js";
    scripts[0].body = "console.log('local lib', location.origin, "
                      "location.pathname)";
    nscripts = 1;
    fetches = 0;
    pf_jsdom_run_scripts(page);
    check("without the flag a local page cannot load file: scripts either",
          fetches == 0 && strstr(cap, "local lib") == NULL);
    check_str("fetch of another local file is refused",
              fetch_result("file:///etc/passwd"),
              "fetch failed: file access blocked\n");
    check_str("...also a relative one", fetch_result("notes.txt"),
              "fetch failed: file access blocked\n");
    check_str("...and http from a file page is cross-origin",
              fetch_result("http://example.com/"),
              "fetch failed: cross-origin request blocked\n");
    check("host never called", nreq == 0);
    expect("localStorage works, in memory",
           "localStorage.setItem('k', 'v'); console.log(localStorage.k)",
           "v\n");
    check("...and is not persisted under a shared origin",
          storage_loads == 0 && storage_saves == 0);
    close_page();

    config(&c);
    c.flags = PF_JSDOM_ALLOW_FILE_ACCESS;
    open_cfg("<body><script src='lib.js'></script></body>", &c);
    scripts[0].url = "file:///home/user/lib.js";
    scripts[0].body = "console.log('local lib', location.origin, "
                      "location.pathname)";
    nscripts = 1;
    pf_jsdom_run_scripts(page);
    check_str("with the flag a local page may load its local scripts", cap,
              "local lib null /home/user/page.html\n");
    check_str("with PF_JSDOM_ALLOW_FILE_ACCESS the host is asked",
              fetch_result("file://localhost/etc/my file"), "ok\n");
    check("  ...never as same-origin", nreq == 1 &&
          reqs[0].same_origin == 0);
    check_str("  ...canonical URL", reqs[0].url, "file:///etc/my%20file");
    check_str("  ...opaque origin", reqs[0].origin, "null");
    check_str("  ...a file URL with another host is malformed",
              fetch_result("file://server/share/x"),
              "fetch failed: invalid URL\n");
    check_str("  ...http is still cross-origin",
              fetch_result("http://example.com/"),
              "fetch failed: cross-origin request blocked\n");
    close_page();

    /* the flag does nothing for a page that is not local */
    base_url = BASE;
    config(&c);
    c.flags = PF_JSDOM_ALLOW_FILE_ACCESS | PF_JSDOM_ALLOW_CROSS_ORIGIN;
    open_cfg("<body></body>", &c);
    check_str("ALLOW_FILE_ACCESS does not open files to http pages",
              fetch_result("file:///etc/passwd"),
              "fetch failed: file access blocked\n");
    check("  ...host not called", nreq == 0);
    close_page();

    base_url = "about:blank";
    open_page("<body></body>");
    check_str("about:blank: nothing is same-origin",
              fetch_result("http://example.com/"),
              "fetch failed: cross-origin request blocked\n");
    close_page();
    base_url = BASE;
}

static void test_huge_lengths(void) {
    char err[128];
    char one[1];
    PfJs *js;
    section("review 3: absurd lengths are refused, not wrapped");
    one[0] = '1';
    open_page("<body></body>");
    check("pf_jsdom_eval(len = SIZE_MAX)",
          pf_jsdom_eval(page, one, (size_t)-1, "x", err, sizeof(err))
          == PF_JS_ERROR && strstr(err, "too large") != NULL);
    check("pf_jsdom_eval(len = SIZE_MAX - 1)",
          pf_jsdom_eval(page, one, (size_t)-2, "x", err, sizeof(err))
          == PF_JS_ERROR);
    check("pf_jsdom_eval(len = SIZE_MAX), no error buffer",
          pf_jsdom_eval(page, one, (size_t)-1, "x", NULL, 0) == PF_JS_ERROR);
    js = pf_js_new(0, 0);
    check("pf_js_eval(len = SIZE_MAX)",
          pf_js_eval(js, one, (size_t)-1, "x", err, sizeof(err))
          == PF_JS_ERROR && strstr(err, "too large") != NULL);
    check("pf_js_eval still works afterwards",
          pf_js_eval(js, one, 1, "x", err, sizeof(err)) == PF_JS_OK);
    pf_js_free(js);
    ev("fetch('big').then(function () { console.log('?!') }, function (e) { "
       "console.log('failed:', e.message) });"
       "fetch('ok').then(function (r) { return r.text() }).then(function (t) "
       "{ console.log('body', t) })");
    pf_jsdom_net_done(page, reqs[0].id, 200, "", one, (size_t)-1, NULL);
    pf_jsdom_net_done(page, reqs[1].id, 200, "", one, 1, NULL);
    drain();
    check_str("pf_jsdom_net_done(len = SIZE_MAX) becomes a failed request",
              cap, "failed: fetch failed: response too large\nbody 1\n");
    expect("page fine afterwards", "console.log(1 + 1)", "2\n");
    close_page();
}

static void test_host_removals(void) {
    PfNode *x;
    PfNode *y;
    size_t freed;
    section("review 4: nodes the host removes are reclaimed");
    open_page("<body><div id=x><p id=xp>in x</p></div><div id=y>"
              "<span id=ys>s</span></div><div id=z></div></body>");
    ev("window.tmp = document.getElementById('x'); tmp.note = 'n';"
       "document.getElementById('xp').deep = 1; tmp = null;"
       "var ys = document.getElementById('ys'); ys.mine = 'kept';");
    check("nothing to reclaim yet", pf_jsdom_reclaim(page) == 0);
    x = byid("x");
    check("x is wrapped", pf_node_user(x) != NULL);
    pf_node_remove(x);                       /* the HOST removes it */
    freed = pf_jsdom_reclaim(page);
    check("host-removed subtree is reclaimed", freed == 1);
    check("...it is really gone", byid("x") == NULL && byid("xp") == NULL);
    /* x is freed memory now: not touched again */

    /* host moves a node a script still holds */
    y = byid("y");
    check("host move", pf_node_append_child(byid("z"), y) == PF_DOM_OK);
    check("a moved, reachable node is not reclaimed",
          pf_jsdom_reclaim(page) == 0);
    expect("script sees the host's move, wrapper state intact",
           "console.log(ys.parentNode.parentNode.id, ys.mine, "
           "document.getElementById('y').parentNode === "
           "document.getElementById('z'))", "z kept true\n");

    /* host removes a subtree a script still holds part of */
    pf_node_remove(y);
    check("held subtree survives reclaim", pf_jsdom_reclaim(page) == 0);
    expect("...and is usable",
           "console.log(ys.isConnected, ys.parentNode.id, ys.mine, "
           "ys.textContent)", "false y kept s\n");
    /* (a dropped tree is found by the engine's collector, which runs when
       enough has been allocated; make that happen) */
    ev("ys = null; var junk = []; for (var j = 0; j < 30000; j++) "
       "junk.push([j]); junk = null;");
    check("...until the script lets go", pf_jsdom_reclaim(page) == 1);

    /* repeated host mutations do not pile up */
    {
        int i;
        size_t total = 0;
        for (i = 0; i < 50; i++) {
            PfNode *n = pf_dom_create_element(doc, "div");
            pf_node_append_child(byid("z"), n);
            ev("document.getElementById('z').lastChild.tag = 1");
            pf_node_remove(n);
            total += pf_jsdom_reclaim(page);
        }
        check("50 host insert/remove rounds: all reclaimed", total == 50);
    }
    close_page();
}

static void test_script_subtrees(void) {
    section("review 5: scripts inside an inserted subtree run");
    open_page("<body><div id=host></div></body>");
    pf_jsdom_run_scripts(page);
    scripts[0].url = "http://example.com/dir/sub.js";
    scripts[0].body = "console.log('external in subtree')";
    nscripts = 1;
    expect("script in a detached subtree runs when the subtree is connected",
           "var d = document.createElement('div');"
           "var s = document.createElement('script');"
           "s.textContent = 'window.ran = (window.ran || 0) + 1; "
           "console.log(\"ran\", document.currentScript === s)';"
           "d.appendChild(s); console.log('detached', window.ran);"
           "document.body.appendChild(d); console.log('after', window.ran)",
           "detached undefined\nran true\nafter 1\n");
    expect("same through a DocumentFragment, in document order",
           "var f = document.createDocumentFragment();"
           "function mk(t) { var e = document.createElement('script'); "
           "e.text = t; return e }"
           "var wrap = document.createElement('section');"
           "f.appendChild(mk('console.log(1)'));"
           "f.appendChild(wrap); wrap.appendChild(document.createElement('p'))"
           ".appendChild(mk('console.log(2)'));"
           "var ext = document.createElement('script'); ext.src = 'sub.js';"
           "wrap.appendChild(ext);"
           "f.appendChild(mk('console.log(3)'));"
           "document.getElementById('host').appendChild(f);"
           "console.log('inserted')",
           "1\n2\n3\ninserted\nexternal in subtree\n");
    expect("insertBefore and replaceChild too; each script runs once",
           "var h = document.getElementById('host');"
           "var a = document.createElement('div'); a.appendChild(mk("
           "'console.log(\"ib\")')); h.insertBefore(a, h.firstChild);"
           "var b = document.createElement('div'); b.appendChild(mk("
           "'console.log(\"rc\")')); h.replaceChild(b, a);"
           "document.body.appendChild(b); h.appendChild(d);"
           "console.log('done', window.ran)",
           "ib\nrc\ndone 1\n");
    expect("scripts that came from innerHTML stay inert",
           "var i = document.createElement('div');"
           "i.innerHTML = '<p><script>console.log(\"inert?!\")<\\/script></p>';"
           "document.body.appendChild(i);"
           "document.body.appendChild(i.querySelector('script'));"
           "var c = mk('console.log(\"clone?!\")').cloneNode(true);"
           "document.body.appendChild(c); console.log('quiet')",
           "quiet\n");
    expect("a script connected by its ancestor's move runs then, not before",
           "var outer = document.createElement('div'), inner = "
           "document.createElement('div');"
           "inner.appendChild(mk('console.log(\"late\", "
           "document.currentScript.isConnected)'));"
           "outer.appendChild(inner); console.log('still detached');"
           "document.body.appendChild(outer)",
           "still detached\nlate true\n");
    close_page();
}

static void test_write_buffers(void) {
    char *t;
    section("review 6: document.write buffers and open elements");
    open_page("<body><div id=a>"
              "<script id=s1>"
              "var n = document.createElement('script');"
              "n.id = 'nested';"
              "n.text = 'document.write(\"<i id=fromnested>N</i>\")';"
              "document.write('<b id=first>1</b>');"
              "document.getElementById('a').appendChild(n);"
              "document.write('<b id=second>2</b>');"
              "</script><u>tail</u></div></body>");
    pf_jsdom_run_scripts(page);
    t = pf_node_inner_html(byid("a"), NULL);
    check("nested script's output sits right after the nested script",
          strstr(t, "<script id=\"nested\">") != NULL &&
          strstr(t, "</script><i id=\"fromnested\">N</i>") != NULL);
    check("outer script's output is whole and right after the outer script",
          strstr(t, "</script><b id=\"first\">1</b><b id=\"second\">2</b>"
                    "<u>tail</u>") != NULL);
    pf_free(t);
    close_page();

    open_page("<body><div id=top>"
              "<script>document.write('<div id=x class=box>')</script>"
              "<p id=mid>static</p>"
              "<script>var seen = document.getElementById('x') !== null;"
              "document.write('inside</div><em id=after>after</em>')</script>"
              "<p id=end>end</p></div></body>");
    pf_jsdom_run_scripts(page);
    check("element opened by one script is closed by the next",
          byid("x") != NULL && byid("mid") != NULL &&
          pf_node_parent(byid("mid")) == byid("x"));
    {
        PfNode *lastn = pf_node_last_child(byid("x"));
        const char *d = lastn ? pf_node_data(lastn, NULL) : NULL;
        check_str("  ...the later text is inside it, after the page content",
                  d ? d : "(not text)", "inside");
        check("  ...and the second script itself, as a parser would have it",
              lastn != NULL && pf_node_prev_sibling(lastn) != NULL &&
              pf_node_is(pf_node_prev_sibling(lastn), "script") &&
              pf_node_first_child(byid("x")) == byid("mid"));
    }
    check("  ...what follows the end tag is after it",
          byid("after") != NULL &&
          pf_node_prev_sibling(byid("after")) == byid("x") &&
          pf_node_next_sibling(byid("after")) == byid("end"));
    expect("  ...and the second script could see the open element",
           "console.log(seen)", "true\n");
    close_page();

    open_page("<body>"
              "<script>document.write('<table id=t><tr><td id=c1>')</script>"
              "cell one"
              "<script>document.write('</td><td id=c2>')</script>"
              "cell two"
              "<script>document.write('</td></tr></table><p id=p>below</p>')"
              "</script><p id=last>last</p></body>");
    pf_jsdom_run_scripts(page);
    {
        PfNode *c1 = byid("c1");
        PfNode *c2 = byid("c2");
        const char *d1 = c1 && pf_node_first_child(c1)
            ? pf_node_data(pf_node_first_child(c1), NULL) : NULL;
        const char *d2 = c2 && pf_node_first_child(c2)
            ? pf_node_data(pf_node_first_child(c2), NULL) : NULL;
        check_str("table cells opened and closed across scripts: cell 1",
                  d1 ? d1 : "(none)", "cell one");
        check_str("  ...cell 2", d2 ? d2 : "(none)", "cell two");
        check("  ...the cells are siblings in one row", c1 != NULL &&
              c2 != NULL && pf_node_parent(c1) == pf_node_parent(c2) &&
              pf_node_next_sibling(c1) == c2);
    }
    (void)t;
    check("  ...content after </table> is outside the table",
          byid("p") != NULL && pf_node_parent(byid("p")) == pf_dom_body(doc)
          && pf_node_next_sibling(byid("p")) == byid("last"));
    {
        PfNode *n = byid("c2");
        while (n != NULL && !pf_node_is(n, "table"))
            n = pf_node_parent(n);
        check("  ...both cells are in the one table", n == byid("t"));
    }
    close_page();

    /* balanced output keeps the simple behaviour */
    open_page("<body><script>document.write('<div id=d1>a</div>')</script>"
              "<p id=q>q</p><script>document.write('<div id=d2>b</div>')"
              "</script></body>");
    pf_jsdom_run_scripts(page);
    check("balanced writes do not capture what follows",
          pf_node_parent(byid("q")) == pf_dom_body(doc) &&
          pf_node_first_child(byid("d1")) != NULL &&
          pf_node_next_sibling(pf_node_first_child(byid("d1"))) == NULL);
    close_page();
}

static void test_storage_quota(void) {
    char *big;
    size_t n = 6000000;
    section("review 7: storage quota only stops growth");
    big = (char *)malloc(n + 32);
    strcpy(big, "{\"k\":\"");
    memset(big + 6, 'x', n);
    strcpy(big + 6 + n, "\",\"s\":\"1\"}");
    open_page("<body></body>");
    storage_big = big;
    expect("an over-quota store loads and can be reduced",
           "var v = localStorage.getItem('k'); console.log(v.length);"
           "localStorage.setItem('k', v); console.log('same value ok');"
           "localStorage.setItem('k', v.slice(0, -1)); "
           "console.log('shrink ok', localStorage.k.length);"
           "try { localStorage.setItem('k', v) } catch (e) "
           "{ console.log('grow:', e.name) }"
           "try { localStorage.setItem('new', 'y') } catch (e) "
           "{ console.log('add:', e.name) }"
           "localStorage.setItem('s', ''); console.log('smaller value ok');"
           "localStorage.removeItem('k'); localStorage.setItem('new', 'y');"
           "console.log('after removal ok', localStorage.length)",
           "6000000\nsame value ok\nshrink ok 5999999\n"
           "grow: QuotaExceededError\nadd: QuotaExceededError\n"
           "smaller value ok\nafter removal ok 2\n");
    expect("quota is counted in UTF-16 units of keys plus values",
           "localStorage.clear(); var half = new Array(2500001).join('\\u00e9');"
           "localStorage.setItem('a', half.slice(1));"
           "localStorage.setItem('b', half.slice(1));"
           "console.log('exactly full ok');"
           "try { localStorage.setItem('c', '') } catch (e) "
           "{ console.log(e.name) }",
           "exactly full ok\nQuotaExceededError\n");
    storage_big = NULL;
    close_page();
    free(big);
}

static void test_tabs(void) {
    section("mini page: tabbed UI");
    open_page("<body><ul id=tabs>"
              "<li class='tab active' data-pane=p1>One</li>"
              "<li class=tab data-pane=p2>Two</li>"
              "<li class=tab data-pane=p3><b id=bold>Three</b></li></ul>"
              "<div id=p1 class=pane>first</div>"
              "<div id=p2 class=pane style='display:none'>second</div>"
              "<div id=p3 class=pane style='display:none'>third</div>"
              "<script>"
              "document.addEventListener('DOMContentLoaded', function () {"
              "  var tabs = document.querySelectorAll('.tab');"
              "  document.getElementById('tabs').addEventListener('click', "
              "function (e) {"
              "    var tab = e.target.closest('.tab'); if (!tab) return;"
              "    tabs.forEach(function (t) { t.classList.toggle('active', "
              "t === tab);"
              "      document.getElementById(t.dataset.pane).style.display = "
              "t === tab ? '' : 'none' });"
              "    document.title = 'Tab ' + tab.textContent;"
              "  });"
              "});</script></body>");
    pf_jsdom_run_scripts(page);
    changed_calls = 0;
    pf_jsdom_click(page, byid("bold"));       /* click lands on the <b> */
    check("one redraw for the whole switch", changed_calls == 1);
    check_str("tab 3 active", pf_attr_get(pf_node_parent(byid("bold")),
              "class", NULL), "tab active");
    check_str("tab 1 inactive", pf_attr_get(pf_node_first_child(byid("tabs")),
              "class", NULL), "tab");
    check_str("pane 1 hidden", pf_attr_get(byid("p1"), "style", NULL),
              "display: none;");
    check_str("pane 2 still hidden (attribute untouched)",
              pf_attr_get(byid("p2"), "style", NULL), "display:none");
    check_str("pane 3 shown", pf_attr_get(byid("p3"), "style", NULL), "");
    expect("title follows", "console.log(document.title)", "Tab Three\n");
    changed_calls = 0;
    pf_jsdom_click(page, byid("tabs"));       /* between tabs: nothing */
    check("click outside any tab changes nothing", changed_calls == 0);
    close_page();
}

static void test_form(void) {
    section("mini page: form validator");
    open_page("<body><form id=f action='/send' method=post "
              "onsubmit='return validate(this)'>"
              "<input id=email name=email value=''>"
              "<span id=msg></span>"
              "<input id=go type=submit value=Send>"
              "<button id=plain type=button>no submit</button>"
              "</form><script>"
              "var submits = 0;"
              "function validate(form) { submits++;"
              "  var v = form.elements.namedItem('email').value;"
              "  var ok = /^[^@ ]+@[^@ ]+$/.test(v);"
              "  document.getElementById('msg').textContent = ok ? '' : "
              "'Please enter an e-mail address';"
              "  form.classList.toggle('invalid', !ok); return ok }"
              "</script></body>");
    pf_jsdom_run_scripts(page);
    check("empty field: submit cancelled", pf_jsdom_click(page, byid("go"))
          == 0);
    {
        char *t = pf_node_text_content(byid("msg"), NULL);
        check_str("message shown", t, "Please enter an e-mail address");
        pf_free(t);
    }
    check_str("form marked", pf_attr_get(byid("f"), "class", NULL), "invalid");
    /* the user types: the host writes the value into the DOM */
    pf_attr_set(byid("email"), "value", "fox@example.com", 15);
    check("valid field: submit goes ahead", pf_jsdom_click(page, byid("go"))
          == 1);
    {
        char *t = pf_node_text_content(byid("msg"), NULL);
        check_str("message cleared", t, "");
        pf_free(t);
    }
    check("host submit callback not used for user clicks",
          hostlog[0] == '\0');
    check("type=button does not submit", pf_jsdom_click(page, byid("plain"))
          == 1);
    expect("validator ran twice", "console.log(submits)", "2\n");
    check("Return key path", pf_jsdom_submit(page, byid("f")) == 1);
    ev("document.getElementById('email').value = 'bad'");
    check("...cancelled when invalid", pf_jsdom_submit(page, byid("f")) == 0);
    /* script-driven submits go to the host callback */
    ev("document.getElementById('email').value = 'a@b';"
       "document.getElementById('go').click();"
       "document.getElementById('f').submit();"
       "document.getElementById('email').value = '';"
       "document.getElementById('f').requestSubmit()");
    check_str("script submits reach the host", hostlog,
              "submit+button f\nsubmit f\n");
    close_page();
}

static void test_fetch_list(void) {
    PfNode *list;
    PfNode *li;
    char *t;
    int n = 0;
    section("mini page: list built from fetch() JSON");
    open_page("<body><h1 id=h>Loading</h1><ul id=list></ul><script>"
              "window.addEventListener('load', function () {"
              "  fetch('/api/items.json').then(function (r) {"
              "    if (!r.ok) throw new Error('HTTP ' + r.status);"
              "    return r.json() }).then(function (data) {"
              "    var ul = document.getElementById('list');"
              "    data.items.forEach(function (it) {"
              "      var li = document.createElement('li');"
              "      var a = document.createElement('a');"
              "      a.href = it.url; a.textContent = it.name;"
              "      li.appendChild(a); li.dataset.id = it.id;"
              "      ul.appendChild(li) });"
              "    document.getElementById('h').textContent = "
              "data.items.length + ' items';"
              "  }).catch(function (e) {"
              "    document.getElementById('h').textContent = 'Error: ' + "
              "e.message });"
              "});</script></body>");
    pf_jsdom_run_scripts(page);
    check("request made on load", nreq == 1 && strcmp(reqs[0].url,
          "http://example.com/api/items.json") == 0);
    changed_calls = 0;
    {
        const char *json = "{\"items\":[{\"id\":1,\"name\":\"Caf\xC3\xA9\","
            "\"url\":\"/a\"},{\"id\":2,\"name\":\"<b>&\",\"url\":\"b.html\"},"
            "{\"id\":3,\"name\":\"three\",\"url\":\"http://x.example/\"}]}";
        pf_jsdom_net_done(page, reqs[0].id, 200,
                          "Content-Type: application/json\r\n", json,
                          strlen(json), NULL);
    }
    check("pump wanted", pf_jsdom_next_delay(page) == 0.0);
    pf_jsdom_pump(page);
    check("one redraw", changed_calls == 1);
    list = byid("list");
    for (li = pf_node_first_child(list); li != NULL;
         li = pf_node_next_sibling(li))
        n++;
    check("three rows", n == 3);
    t = pf_node_inner_html(list, NULL);
    check_str("rows", t,
              "<li data-id=\"1\"><a href=\"/a\">Caf\xC3\xA9</a></li>"
              "<li data-id=\"2\"><a href=\"b.html\">&lt;b&gt;&amp;</a></li>"
              "<li data-id=\"3\"><a href=\"http://x.example/\">three</a></li>");
    pf_free(t);
    t = pf_node_text_content(byid("h"), NULL);
    check_str("heading", t, "3 items");
    pf_free(t);
    check("links in the new rows are followed", pf_jsdom_click(page,
          pf_node_first_child(pf_node_last_child(list))) == 1);
    close_page();

    open_page("<body><h1 id=h>Loading</h1><script>"
              "fetch('/api/items.json').then(function (r) { "
              "if (!r.ok) throw new Error('HTTP ' + r.status) })"
              ".catch(function (e) { document.getElementById('h')"
              ".textContent = 'Error: ' + e.message })</script></body>");
    pf_jsdom_run_scripts(page);
    pf_jsdom_net_done(page, reqs[0].id, 500, NULL, "", 0, NULL);
    pf_jsdom_pump(page);
    t = pf_node_text_content(byid("h"), NULL);
    check_str("server error shown", t, "Error: HTTP 500");
    pf_free(t);
    close_page();
}

static void test_inert_documents(void) {
    section("inert documents: createHTMLDocument, DOMParser");
    open_page("<head><title>Main</title></head><body><div id=out></div>"
              "<script>var ran = 0;</script></body>");
    pf_jsdom_run_scripts(page);
    expect("implementation exists",
           "console.log(typeof document.implementation.createHTMLDocument)",
           "function\n");
    expect("empty document has head and body",
           "var d = document.implementation.createHTMLDocument('');"
           "console.log(d.nodeType, d.documentElement.nodeName, "
           "!!d.head, !!d.body, d.body.childNodes.length)",
           "9 HTML true true 0\n");
    expect("title argument",
           "console.log(document.implementation.createHTMLDocument('T x')"
           ".title, document.title)", "T x Main\n");
    /* jQuery's support test and parseHTML */
    expect("jQuery support.createHTMLDocument",
           "var b = document.implementation.createHTMLDocument('').body;"
           "b.innerHTML = '<form></form><form></form>';"
           "console.log(b.childNodes.length === 2)", "true\n");
    expect("jQuery parseHTML flow: base stays in the inert head",
           "var c = document.implementation.createHTMLDocument('');"
           "var base = c.createElement('base');"
           "base.href = 'http://elsewhere.example/';"
           "c.head.appendChild(base);"
           "var t = c.createDocumentFragment().appendChild(c.createElement('div'));"
           "t.innerHTML = '<p class=x>hi <a href=q>q</a></p>"
           "<script>ran = 1</script><img src=x onerror=\"ran = 2\">';"
           "var p = t.firstChild;"
           "document.getElementById('out').appendChild(p);"
           "console.log(document.querySelector('#out p.x').textContent,"
           " document.baseURI, ran)",
           "hi q http://example.com/dir/page.html?q=1#top 0\n");
    expect("lookups stay inside the inert document",
           "var d = document.implementation.createHTMLDocument('');"
           "d.body.innerHTML = '<i id=out>in</i>';"
           "console.log(d.getElementById('out').textContent,"
           " d.querySelectorAll('i').length,"
           " document.getElementById('out').nodeName)", "in 1 DIV\n");
    expect("DOMParser text/html",
           "var d = new DOMParser().parseFromString("
           "'<title>P</title><p>one</p><p>two</p>', 'text/html');"
           "console.log(d.title, d.body.getElementsByTagName('p').length,"
           " d.head.firstChild.nodeName, d instanceof Document)",
           "P 2 TITLE true\n");
    expect("DOMParser other types throw",
           "try { new DOMParser().parseFromString('<a/>', 'text/xml') }"
           "catch (e) { console.log(e.name) }", "TypeError\n");
    expect("inert documents are not connected",
           "var d = document.implementation.createHTMLDocument('');"
           "console.log(d.body.isConnected, document.contains(d.body))",
           "false false\n");
    expect("no scripts ran", "console.log(ran)", "0\n");
    close_page();

    section("review: Set-Cookie never reaches scripts");
    open_page("<body></body>");
    pf_jsdom_run_scripts(page);
    nreq = 0;
    cap_reset();
    ev("var x = new XMLHttpRequest(); x.open('GET', '/c');"
       "x.onload = function () { console.log(JSON.stringify("
       "x.getAllResponseHeaders()), x.getResponseHeader('set-cookie')) };"
       "x.send(); fetch('/d').then(function (r) {"
       " console.log('fetch', r.headers.get('Set-Cookie'), r.headers.get('x-b')) })");
    check("two requests", nreq == 2);
    if (nreq == 2) {
        pf_jsdom_net_done(page, reqs[0].id, 200,
                          "X-A: 1\r\nSet-Cookie: s=1; HttpOnly\r\n"
                          "set-cookie2 : t=2\r\nSET-COOKIE:u=3\r\n"
                          "Set-Cookie-Like: keep\r\n", "x", 1, NULL);
        pf_jsdom_net_done(page, reqs[1].id, 200,
                          "Set-Cookie: s=1\nX-B: 2\n", "y", 1, NULL);
        pf_jsdom_pump(page);
        pf_jsdom_pump(page);
        check_str("cookies stripped, other headers kept", cap,
                  "\"x-a: 1\\r\\nset-cookie-like: keep\\r\\n\" null\n"
                  "fetch null 2\n");
    }
    close_page();
}

int main(void) {
    unsigned one = 1;
    printf("pocketfox_jsdom tests (%s, %s, %s-endian, %d-bit)\n",
           pf_js_engine_version(), pf_dom_engine(),
           (*(unsigned char *)&one == 1) ? "little" : "big",
           (int)(sizeof(void *) * 8));
    test_basics();
    test_identity();
    test_mutation();
    test_events();
    test_runaway();
    test_scripts();
    test_timers();
    test_net();
    test_window();
    test_free();
    test_churn();
    test_origin_is_decided_in_c();
    test_file_origin();
    test_review_pass2();
    test_huge_lengths();
    test_host_removals();
    test_script_subtrees();
    test_write_buffers();
    test_storage_quota();
    test_tabs();
    test_form();
    test_fetch_list();
    test_inert_documents();
    printf("\n%d passed, %d failed\n", passes, fails);
    return fails ? 1 : 0;
}
