#include "pocketfox_http.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

struct PocketFoxSSL {};

PocketFoxSSL *pocketfox_ssl_new(void) { return NULL; }
void pocketfox_ssl_free(PocketFoxSSL *ctx) { (void)ctx; }
int pocketfox_ssl_connect(PocketFoxSSL *ctx, const char *hostname, int port) {
    (void)ctx;
    (void)hostname;
    (void)port;
    return -1;
}
int pocketfox_ssl_read(PocketFoxSSL *ctx, unsigned char *buf, size_t len) {
    (void)ctx;
    (void)buf;
    (void)len;
    return -1;
}
int pocketfox_ssl_write(PocketFoxSSL *ctx, const unsigned char *buf, size_t len) {
    (void)ctx;
    (void)buf;
    (void)len;
    return -1;
}
void pocketfox_ssl_close(PocketFoxSSL *ctx) { (void)ctx; }
const char *pocketfox_ssl_error(PocketFoxSSL *ctx) {
    (void)ctx;
    return "stub";
}

static void assert_url(const char *input,
                       const char *scheme,
                       const char *host,
                       int port,
                       const char *path) {
    PfURL parsed;
    int ok = pf_parse_url(input, &parsed);

    assert(ok == 1);
    assert(strcmp(parsed.scheme, scheme) == 0);
    assert(strcmp(parsed.host, host) == 0);
    assert(parsed.port == port);
    assert(strcmp(parsed.path, path) == 0);
}

int main(void) {
    PfURL parsed;

    assert_url("https://example.com/index.html",
               "https", "example.com", 443, "/index.html");
    assert_url("http://example.com:8080/path?q=1",
               "http", "example.com", 8080, "/path?q=1");
    assert_url("example.com",
               "https", "example.com", 443, "/");
    /* The request target must start with '/': "GET ?agent=... HTTP/1.1" is
     * not valid HTTP, so a bare "?query" after the host becomes "/?query". */
    assert_url("https://example.com?agent=pocketfox",
               "https", "example.com", 443, "/?agent=pocketfox");
    /* Fragments are never sent to the server. */
    assert_url("https://example.com/page.html#section",
               "https", "example.com", 443, "/page.html");
    assert_url("https://example.com#top",
               "https", "example.com", 443, "/");

    memset(&parsed, 0x7f, sizeof(parsed));
    assert(pf_parse_url("https://", &parsed) == 0);
    assert(strcmp(parsed.path, "/") == 0);
    assert(strcmp(parsed.scheme, "https") == 0);

    printf("pocketfox_http URL parser tests passed\n");

    /* RFC 3986 section 5.4 reference resolution examples, base below.
     * PocketFox drops #fragments (never sent to the server), so expected
     * values are the RFC's with the fragment removed. */
    {
        static const char *base = "http://a/b/c/d;p?q";
        static const char *cases[][2] = {
            /* 5.4.1 normal */
            {"g", "http://a/b/c/g"},           {"./g", "http://a/b/c/g"},
            {"g/", "http://a/b/c/g/"},         {"/g", "http://a/g"},
            {"//g", "http://g"},               {"?y", "http://a/b/c/d;p?y"},
            {"g?y", "http://a/b/c/g?y"},       {"g#s", "http://a/b/c/g"},
            {"g?y#s", "http://a/b/c/g?y"},     {";x", "http://a/b/c/;x"},
            {"g;x", "http://a/b/c/g;x"},       {"g;x?y#s", "http://a/b/c/g;x?y"},
            {".", "http://a/b/c/"},            {"./", "http://a/b/c/"},
            {"..", "http://a/b/"},             {"../", "http://a/b/"},
            {"../g", "http://a/b/g"},          {"../..", "http://a/"},
            {"../../", "http://a/"},           {"../../g", "http://a/g"},
            /* 5.4.2 abnormal */
            {"../../../g", "http://a/g"},      {"../../../../g", "http://a/g"},
            {"/./g", "http://a/g"},            {"/../g", "http://a/g"},
            {"g.", "http://a/b/c/g."},         {".g", "http://a/b/c/.g"},
            {"g..", "http://a/b/c/g.."},       {"..g", "http://a/b/c/..g"},
            {"./../g", "http://a/b/g"},        {"./g/.", "http://a/b/c/g/"},
            {"g/./h", "http://a/b/c/g/h"},     {"g/../h", "http://a/b/c/h"},
            {"g;x=1/./y", "http://a/b/c/g;x=1/y"}, {"g;x=1/../y", "http://a/b/c/y"},
            {"g?y/./x", "http://a/b/c/g?y/./x"},   {"g?y/../x", "http://a/b/c/g?y/../x"},
            {"g#s/./x", "http://a/b/c/g"},     {"g#s/../x", "http://a/b/c/g"},
            /* absolute */
            {"https://example.com/x", "https://example.com/x"},
            {"HTTP://Example.com/", "HTTP://Example.com/"},
            {NULL, NULL}
        };
        char out[2048];
        int k, failures = 0;
        for (k = 0; cases[k][0]; k++) {
            int r = pf_resolve_url(base, cases[k][0], out, sizeof(out));
            if (r != PF_URL_OK || strcmp(out, cases[k][1]) != 0) {
                printf("  FAIL resolve %-14s -> %s (want %s, r=%d)\n",
                       cases[k][0], r == PF_URL_OK ? out : "-", cases[k][1], r);
                failures++;
            }
        }
        assert(pf_resolve_url(base, "#s", out, sizeof(out)) == PF_URL_SAME_DOC);
        assert(pf_resolve_url(base, "", out, sizeof(out)) == PF_URL_SAME_DOC);
        assert(pf_resolve_url(base, "mailto:x@y.z", out, sizeof(out)) == PF_URL_UNSUPPORTED);
        assert(pf_resolve_url(base, "javascript:void(0)", out, sizeof(out)) == PF_URL_UNSUPPORTED);
        assert(pf_resolve_url(base, "g:h", out, sizeof(out)) == PF_URL_UNSUPPORTED);
        /* Port and https carry over; a long result is refused, not truncated. */
        assert(pf_resolve_url("https://h.example:8443/a/b", "c?d=1&e=2", out, sizeof(out)) == PF_URL_OK);
        assert(strcmp(out, "https://h.example:8443/a/c?d=1&e=2") == 0);
        assert(pf_resolve_url("https://h.example/", "verylongpath", out, 20) == PF_URL_UNSUPPORTED);
        assert(failures == 0);
        printf("pf_resolve_url: %d RFC 3986 cases passed\n", k);
    }
    return 0;
}
