/* SPDX-License-Identifier: MIT
 *   cc -std=c99 -I.. test_cookies.c ../pocketfox_cookies.c -lpthread
 */
#include "../pocketfox_cookies.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

static int fails = 0;
static const time_t NOW = 1764900000;   /* 2025-12-05 */
#define CHECK(cond, label) do { int ok_ = (cond); \
    printf(ok_ ? "  PASS: %s\n" : "  FAIL: %s\n", label); if (!ok_) fails++; } while (0)

static const char *hdr(const char *host, const char *path, int https) {
    static char b[8192];
    pf_cookies_header(host, path, https, NOW, b, sizeof(b));
    return b;
}

int main(void) {
    char file[256];
    int k;

    /* dates (RFC 6265 5.1.1 accepts all the formats seen in the wild) */
    CHECK(pf_cookie_parse_date("Wed, 09 Jun 2021 10:18:14 GMT") == 1623233894, "RFC 1123 date");
    CHECK(pf_cookie_parse_date("Wednesday, 09-Jun-21 10:18:14 GMT") == 1623233894, "RFC 850 date, 2-digit year");
    CHECK(pf_cookie_parse_date("Wed Jun  9 10:18:14 2021") == 1623233894, "asctime date");
    CHECK(pf_cookie_parse_date("not a date") == -1, "garbage date refused");
    CHECK(pf_cookie_parse_date("Wed, 32 Jun 2021 10:18:14 GMT") == -1, "day 32 refused");

    CHECK(pf_cookies_set("www.example.com", "/a/b", 1, "sid=abc; Path=/; Secure; HttpOnly", NOW) == 1, "set");
    CHECK(strcmp(hdr("www.example.com", "/x", 1), "sid=abc") == 0, "sent back to the same host");
    CHECK(strcmp(hdr("www.example.com", "/x", 0), "") == 0, "Secure cookie not sent over http");
    CHECK(strcmp(hdr("example.com", "/", 1), "") == 0, "host-only: not sent to the parent domain");
    CHECK(strcmp(hdr("evil.com", "/", 1), "") == 0, "not sent to another site");

    CHECK(pf_cookies_set("www.example.com", "/", 1, "pref=dark; Domain=.example.com; Max-Age=3600", NOW) == 1,
          "Domain=.example.com from www");
    CHECK(strstr(hdr("news.example.com", "/", 1), "pref=dark") != NULL, "domain cookie reaches a sibling subdomain");
    CHECK(strstr(hdr("badexample.com", "/", 1), "pref=dark") == NULL, "not a suffix-of-string match");

    CHECK(pf_cookies_set("evil.com", "/", 1, "x=1; Domain=example.com", NOW) == -1, "other site's domain refused");
    CHECK(pf_cookies_set("a.foo.co.uk", "/", 1, "x=1; Domain=co.uk", NOW) == -1, "public suffix co.uk refused");
    CHECK(pf_cookies_set("a.example.com", "/", 1, "x=1; Domain=com", NOW) == -1, "bare TLD refused");
    CHECK(pf_cookies_set("me.github.io", "/", 1, "x=1; Domain=github.io", NOW) == -1, "github.io refused");
    CHECK(pf_cookies_set("192.168.0.1", "/", 0, "x=1; Domain=0.1", NOW) == -1, "IP address is not a domain");

    CHECK(pf_cookies_set("www.example.com", "/", 0, "sid=hijack", NOW) == -1 &&
          strstr(hdr("www.example.com", "/", 1), "sid=abc") != NULL,
          "http cannot overwrite a Secure cookie (RFC 6265bis 5.7)");
    CHECK(pf_cookies_set("www.example.com", "/", 0, "sid=x; Secure", NOW) == -1, "Secure set over http refused");
    CHECK(pf_cookies_set("www.example.com", "/", 1, "__Host-a=1; Secure; Domain=example.com; Path=/", NOW) == -1,
          "__Host- with Domain refused");
    CHECK(pf_cookies_set("www.example.com", "/", 1, "__Host-a=1; Secure; Path=/", NOW) == 1, "__Host- valid");
    CHECK(pf_cookies_set("www.example.com", "/", 1, "__Secure-b=1", NOW) == -1, "__Secure- without Secure refused");
    CHECK(pf_cookies_set("www.example.com", "/", 1, "novalue", NOW) == -1, "no '=': ignored");
    CHECK(pf_cookies_set("www.example.com", "/", 1, "a=b\r\nX-Evil: 1", NOW) == -1, "CR/LF refused (header injection)");

    /* paths */
    pf_cookies_set("p.example.org", "/docs/page.html", 1, "d=1", NOW);    /* default path /docs */
    CHECK(strstr(hdr("p.example.org", "/docs/x", 1), "d=1") != NULL, "default path /docs matches /docs/x");
    CHECK(strstr(hdr("p.example.org", "/docsx", 1), "d=1") == NULL, "/docs does not match /docsx");
    CHECK(strstr(hdr("p.example.org", "/", 1), "d=1") == NULL, "/docs does not match /");
    pf_cookies_set("p.example.org", "/", 1, "r=1; Path=/", NOW);
    CHECK(strcmp(hdr("p.example.org", "/docs/x", 1), "d=1; r=1") == 0, "longer path first");

    /* expiry and deletion */
    pf_cookies_set("t.example.net", "/", 1, "gone=1; Expires=Wed, 09 Jun 2021 10:18:14 GMT", NOW);
    CHECK(strcmp(hdr("t.example.net", "/", 1), "") == 0, "already-expired cookie not stored");
    pf_cookies_set("t.example.net", "/", 1, "keep=1; Max-Age=60", NOW);
    CHECK(strcmp(hdr("t.example.net", "/", 1), "keep=1") == 0, "Max-Age cookie stored");
    CHECK(pf_cookies_set("t.example.net", "/", 1, "keep=; Max-Age=0", NOW) == 0 &&
          strcmp(hdr("t.example.net", "/", 1), "") == 0, "Max-Age=0 deletes");
    pf_cookies_set("t.example.net", "/", 1, "m=1; Max-Age=60; Expires=Wed, 09 Jun 2021 10:18:14 GMT", NOW);
    CHECK(strcmp(hdr("t.example.net", "/", 1), "m=1") == 0, "Max-Age wins over Expires");
    {
        char b[256];
        pf_cookies_header("t.example.net", "/", 1, NOW + 61, b, sizeof(b));
        CHECK(strcmp(b, "") == 0, "expires on time");
    }

    /* limits */
    for (k = 0; k < 80; k++) {
        char c[64];
        snprintf(c, sizeof(c), "n%d=v; Max-Age=999", k);
        pf_cookies_set("flood.example.com", "/", 1, c, NOW);
    }
    {
        char b[8192];
        int n = pf_cookies_header("flood.example.com", "/", 1, NOW, b, sizeof(b));
        /* +1: pref=dark, set for all of example.com, is sent here too */
        CHECK(n == PF_COOKIES_PER_DOMAIN + 1 && strstr(b, "pref=dark") && strstr(b, "n79=v") && !strstr(b, "n0=v;"),
              "per-domain limit keeps the newest 50");
        if (n != PF_COOKIES_PER_DOMAIN + 1) printf("        n=%d count=%lu\n", n, (unsigned long)pf_cookies_count());
    }

    /* persistence: only non-session cookies, file mode 0600 */
    snprintf(file, sizeof(file), "%s/pf_cookies_test.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    {
        int saved = pf_cookies_save(file, NOW), loaded;
        size_t before = pf_cookies_count();
        pf_cookies_clear();
        loaded = pf_cookies_load(file, NOW);
        CHECK(saved > 0 && loaded == saved && pf_cookies_count() < before,
              "save/load keeps persistent cookies, drops session ones");
        CHECK(strstr(hdr("news.example.com", "/", 1), "pref=dark") != NULL, "loaded cookie is sent");
        CHECK(strcmp(hdr("www.example.com", "/x", 1), "pref=dark") == 0, "session cookie sid not persisted");
        unlink(file);
    }
    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
