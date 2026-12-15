/* SPDX-License-Identifier: MIT
 *   cc -std=c99 -I.. test_cache.c ../pocketfox_cache.c ../pocketfox_http.c ../pocketfox_cookies.c ../pocketfox_ssl_tiger.c -lz -lpthread
 */
#include "../pocketfox_cache.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond, label) do { int ok_ = (cond); \
    printf(ok_ ? "  PASS: %s\n" : "  FAIL: %s\n", label); if (!ok_) fails++; } while (0)

static HttpResponse *page(const char *url, size_t n, int status, unsigned seed) {
    HttpResponse *r = (HttpResponse *)calloc(1, sizeof(HttpResponse));
    size_t i;
    r->status_code = status;
    snprintf(r->final_url, sizeof(r->final_url), "%s", url);
    strcpy(r->content_type, "text/html");
    r->body = (char *)malloc(n + 1);
    {   /* random words and tags: compresses roughly like real HTML */
        static const char *const W[] = { "<p>", "</p>\n", "<a href=\"/wiki/", "\">", "</a> ",
            "the ", "PowerPC ", "computer ", "Apple ", "of ", "and ", "<div class=\"x\">",
            "</div>\n", "G5 ", "processor ", "memory " };
        i = 0;
        while (i < n) {
            const char *w;
            size_t wl;
            seed = seed * 1103515245u + 12345u;
            w = W[(seed >> 16) % 16];
            wl = strlen(w);
            if (wl > n - i) wl = n - i;
            memcpy(r->body + i, w, wl);
            i += wl;
        }
    }
    r->body[n] = '\0';
    r->body_len = n;
    return r;
}

int main(void) {
    HttpResponse *a = page("https://a.example/", 262144, 200, 1), *g;
    size_t p, c, o;
    int k;

    CHECK(pf_cache_put("https://a.example", a) == 0, "put a 256 KB page");
    g = pf_cache_get("https://a.example/");
    CHECK(g && g->body_len == a->body_len && memcmp(g->body, a->body, a->body_len) == 0 &&
          g->body[g->body_len] == '\0' && strcmp(g->content_type, "text/html") == 0,
          "get returns the same bytes, NUL-terminated");
    http_response_free(g);
    g = pf_cache_get("https://a.example");
    CHECK(g != NULL, "found by the requested (pre-redirect) URL too");
    http_response_free(g);
    pf_cache_stats(&p, &c, &o);
    printf("        256 KB page held in %lu bytes\n", (unsigned long)c);
    CHECK(p == 1 && c < o / 2, "stored compressed");

    { HttpResponse *e = page("https://e.example/", 100, 404, 2);
      CHECK(pf_cache_put(NULL, e) != 0 && !pf_cache_get("https://e.example/"), "error pages not cached");
      http_response_free(e); }
    { HttpResponse *t = page("https://t.example/", 100, 200, 3); t->truncated = 1;
      CHECK(pf_cache_put(NULL, t) != 0, "truncated pages not cached"); http_response_free(t); }

    for (k = 0; k < 60; k++) {          /* more pages than slots and bytes */
        char u[64];
        HttpResponse *x;
        snprintf(u, sizeof(u), "https://p%d.example/", k);
        x = page(u, 200000, 200, (unsigned)k + 10);
        pf_cache_put(NULL, x);
        http_response_free(x);
    }
    pf_cache_stats(&p, &c, &o);
    CHECK(p <= PF_CACHE_MAX_PAGES && c <= PF_CACHE_MAX_BYTES, "page and byte limits hold");
    printf("        %lu pages, %lu KB compressed for %lu KB of HTML\n",
           (unsigned long)p, (unsigned long)(c / 1024), (unsigned long)(o / 1024));
    g = pf_cache_get("https://p59.example/");
    CHECK(g != NULL, "newest page kept");
    http_response_free(g);
    CHECK(pf_cache_get("https://a.example/") == NULL, "oldest page evicted");

    pf_cache_put(NULL, a);
    a->body[0] = 'X';
    pf_cache_put(NULL, a);
    g = pf_cache_get("https://a.example/");
    CHECK(g && g->body[0] == 'X', "re-put replaces the old copy");
    http_response_free(g);
    pf_cache_clear();
    pf_cache_stats(&p, &c, NULL);
    CHECK(p == 0 && c == 0, "clear empties it");
    http_response_free(a);
    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
