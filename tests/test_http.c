/* SPDX-License-Identifier: MIT
 * Tests for pocketfox_http.c against tests/http_test_server.py (plain HTTP
 * on 127.0.0.1; the TLS layer is stubbed out by building
 * pocketfox_ssl_tiger.c without HAVE_MBEDTLS). Run: tests/run_http_tests.sh
 */
#include "../pocketfox_http.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int fails = 0;
static char base[64];

#define CHECK(cond, label) do { int ok_ = (cond); \
    printf(ok_ ? "  PASS: %s\n" : "  FAIL: %s\n", label); if (!ok_) fails++; } while (0)

static HttpResponse *get(const char *path) {
    char url[256];
    snprintf(url, sizeof(url), "%s%s", base, path);
    return http_fetch(url, 5);
}

static int connections(void) {
    HttpResponse *r = get("/stats");
    int n = r && r->body ? atoi(r->body) : -1;
    http_response_free(r);
    return n;
}

static volatile int stop_flag = 0;
static void *press_stop(void *arg) {
    (void)arg;
    usleep(1500 * 1000);
    stop_flag = 1;
    return NULL;
}

int main(int argc, char **argv) {
    HttpResponse *r;
    size_t page_len = strlen("<html><head><title>T</title></head><body><p>") + 20000 +
                      strlen("</p></body></html>");
    int c0, c1;

    snprintf(base, sizeof(base), "http://127.0.0.1:%s", argc > 1 ? argv[1] : "8765");

    r = get("/cl");
    CHECK(r && r->status_code == 200 && r->body_len == page_len, "Content-Length body");
    CHECK(r && strcmp(r->content_type, "text/html") == 0, "Content-Type parsed");
    http_response_free(r);

    r = get("/chunked");
    CHECK(r && r->body_len == page_len && strstr(r->body, "</html>"), "chunked with extensions and trailer");
    http_response_free(r);

    r = get("/gzip");
    CHECK(r && r->body_len == page_len && r->wire_len < page_len / 10 && !r->error[0],
          "gzip decoded (wire < 10% of page)");
    if (r) printf("        gzip: %lu bytes on the wire -> %lu bytes\n",
                  (unsigned long)r->wire_len, (unsigned long)r->body_len);
    http_response_free(r);

    r = get("/deflate-zlib");
    CHECK(r && r->body_len == page_len && !r->error[0], "deflate (zlib wrapper)");
    http_response_free(r);

    r = get("/deflate-raw");
    CHECK(r && r->body_len == page_len && !r->error[0], "deflate (raw, as some servers send)");
    http_response_free(r);

    r = get("/bad-gzip");
    CHECK(r && r->error[0] && r->body && r->body_len == 0, "corrupt gzip: error, empty body (not NULL)");
    http_response_free(r);

    /* keep-alive: several requests, one connection */
    c0 = connections();
    r = get("/cl"); http_response_free(r);
    r = get("/gzip"); CHECK(r && r->reused, "second request reuses the connection"); http_response_free(r);
    r = get("/chunked"); http_response_free(r);
    c1 = connections();
    CHECK(c1 == c0, "4 requests, no new connections");
    if (c1 != c0) printf("        connections %d -> %d\n", c0, c1);

    r = get("/close");
    CHECK(r && r->body_len == page_len, "close-delimited body");
    http_response_free(r);
    r = get("/cl");
    CHECK(r && r->status_code == 200 && !r->reused, "close-delimited connection is not reused");
    http_response_free(r);

    r = get("/close-header"); http_response_free(r);
    r = get("/cl"); CHECK(r && r->status_code == 200 && !r->reused, "Connection: close is honoured");
    http_response_free(r);

    r = get("/stale"); http_response_free(r);
    usleep(500 * 1000);
    r = get("/cl");
    CHECK(r && r->status_code == 200 && r->body_len == page_len,
          "server closed the idle connection: retried on a new one");
    http_response_free(r);

    r = get("/redir");
    CHECK(r && r->status_code == 200 && r->redirect_count == 1 &&
          strstr(r->final_url, "/cl?from=redir"), "relative redirect followed");
    http_response_free(r);

    r = get("/continue");
    CHECK(r && r->status_code == 200 && r->body_len == 5, "100 Continue skipped");
    http_response_free(r);

    r = get("/204");
    CHECK(r && r->status_code == 204 && r->body && r->body_len == 0, "204: no body, still a string");
    http_response_free(r);

    r = get("/hugechunk");
    CHECK(r && r->status_code == -1 && strstr(r->error, "Chunk too large"), "absurd chunk size refused");
    http_response_free(r);

    r = get("/big");
    CHECK(r && r->truncated && r->body_len == 8 * 1024 * 1024, "10 MB body capped at 8 MB");
    http_response_free(r);

    r = get("/bomb");
    CHECK(r && r->truncated && r->body_len == 16 * 1024 * 1024 && r->wire_len < 200000,
          "gzip bomb (64 MB) capped at 16 MB");
    http_response_free(r);

    {
        pthread_t t;
        time_t t0 = time(NULL);
        char url[256];
        snprintf(url, sizeof(url), "%s/slow", base);
        pthread_create(&t, NULL, press_stop, NULL);
        r = http_fetch_cancellable(url, 5, &stop_flag);
        pthread_join(t, NULL);
        CHECK(r && r->status_code == -1 && strcmp(r->error, "Stopped") == 0 &&
              time(NULL) - t0 <= 4, "Stop ends a stalled download within ~1 s");
        if (r) printf("        error=\"%s\" after %ld s\n", r->error, (long)(time(NULL) - t0));
        http_response_free(r);
    }

    r = http_fetch("http://127.0.0.1:1/", 5);
    CHECK(r && r->status_code == -1 && r->error[0], "connection refused reported");
    http_response_free(r);

    http_close_idle();
    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
