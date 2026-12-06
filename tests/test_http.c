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
#include <sys/stat.h>
#include <sys/time.h>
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

#define DL_SIZE (3ULL * 1024 * 1024)

typedef struct {
    int calls, monotonic;
    unsigned long long last_got;
    long long total;
} Prog;

static void on_progress(void *ctx, unsigned long long got, long long total) {
    Prog *p = (Prog *)ctx;
    if (p->calls == 0) p->monotonic = 1;
    if (got < p->last_got) p->monotonic = 0;
    p->calls++;
    p->last_got = got;
    p->total = total;
}

static int exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/* Is the file exactly n bytes of the test server's pattern (i % 251)? */
static int file_is_pattern(const char *path, unsigned long long n) {
    FILE *f = fopen(path, "rb");
    unsigned long long i = 0;
    int ch, ok = 1;
    if (!f) return 0;
    while ((ch = getc(f)) != EOF) {
        if ((unsigned long long)ch != i % 251) ok = 0;
        i++;
    }
    fclose(f);
    return ok && i == n;
}

/* ---- resumable downloads ---- */

/* Progress callback that presses Stop once `at` bytes are in. */
typedef struct {
    volatile int stop;
    unsigned long long at, first_got;
    int calls;
} StopAt;

static void stop_at(void *ctx, unsigned long long got, long long total) {
    StopAt *s = (StopAt *)ctx;
    (void)total;
    if (s->calls++ == 0) s->first_got = got;
    if (s->at && got >= s->at) s->stop = 1;
}

/* What the server's route saw last: "range|if-range|status|hits". */
static void seen(const char *route, char *out, size_t outsz) {
    char path[64];
    HttpResponse *r;
    snprintf(path, sizeof(path), "/seen/%s", route);
    r = get(path);
    snprintf(out, outsz, "%s", r && r->body ? r->body : "");
    http_response_free(r);
}

static void dl_paths(const char *dir, const char *name, char *path, char *part, char *meta) {
    snprintf(path, 600, "%s/%s", dir, name);
    snprintf(part, 620, "%s.part", path);
    snprintf(meta, 640, "%s.part.meta", path);
}

/* Download route, pressing Stop at 1 MB: leaves a .part. */
static void interrupt_at_1mb(const char *route, const char *path, unsigned long long *have) {
    char url[256];
    StopAt sa;
    HttpResponse *r;
    memset(&sa, 0, sizeof(sa));
    sa.at = 1024 * 1024;
    snprintf(url, sizeof(url), "%s/r/%s", base, route);
    r = http_download(url, path, 5, &sa.stop, 0, stop_at, &sa);
    *have = 0;
    CHECK(r && strcmp(r->error, "Stopped") == 0 && pf_download_partial(path, have, NULL) == 1 &&
          *have >= 1024 * 1024 && *have < DL_SIZE, "  (interrupted at ~1 MB, .part kept)");
    http_response_free(r);
}

static void resume_case(const char *dir, const char *route, int expect_resumed, const char *label) {
    char path[600], part[620], meta[640], url[256], sv[256], want[300];
    unsigned long long have = 0, h2 = 0;
    long long total = 0;
    StopAt sa;
    HttpResponse *r;
    dl_paths(dir, route, path, part, meta);
    interrupt_at_1mb(route, path, &have);
    CHECK(pf_download_partial(path, &h2, &total) == 1 && h2 == have && total == (long long)DL_SIZE,
          "  pf_download_partial reports size and total");
    memset(&sa, 0, sizeof(sa));
    snprintf(url, sizeof(url), "%s/r/%s", base, route);
    r = http_download(url, path, 5, NULL, PF_DL_RESUME, stop_at, &sa);
    CHECK(r && !r->error[0] && file_is_pattern(path, DL_SIZE) && !exists(part) && !exists(meta) &&
          r->download_bytes == DL_SIZE && r->download_total == (long long)DL_SIZE &&
          r->resumed == expect_resumed && r->restarted == !expect_resumed, label);
    if (r) printf("        status %d resumed %d restarted %d, progress started at %llu (had %llu)%s%s\n",
                  r->status_code, r->resumed, r->restarted, sa.first_got, have,
                  r->error[0] ? ", error: " : "", r->error);
    if (expect_resumed)
        CHECK(sa.first_got == have, "  progress continues from the resume point");
    http_response_free(r);
    seen(route, sv, sizeof(sv));
    snprintf(want, sizeof(want), "bytes=%llu-|", have);
    CHECK(strncmp(sv, want, strlen(want)) == 0, "  server saw Range: bytes=N-");
    printf("        server saw \"%s\"\n", sv);
    CHECK(pf_download_partial(path, NULL, NULL) == 0, "  no partial left after success");
    unlink(path);
}

/* Write a .part of the first n pattern bytes and its .meta. */
static void make_part(const char *part, const char *meta, unsigned long long n,
                      const char *etag, long long total) {
    FILE *f = fopen(part, "wb");
    unsigned long long i;
    if (f) {
        for (i = 0; i < n; i++) putc((int)(i % 251), f);
        fclose(f);
    }
    f = fopen(meta, "w");
    if (f) {
        fprintf(f, "%s/r/etag\n%s\n\n%lld\n", base, etag, total);
        fclose(f);
    }
}

static void test_resume(const char *dir) {
    char path[600], part[620], meta[640], url[256], sv[256];
    unsigned long long have;
    HttpResponse *r;

    resume_case(dir, "etag", 1, "resume with a strong ETag: 206 appended, file identical");
    seen("etag", sv, sizeof(sv));
    CHECK(strstr(sv, "|\"v1\"|206") != NULL, "  If-Range sent the ETag");
    resume_case(dir, "lastmod", 1, "resume with a weak ETag: If-Range uses Last-Modified");
    seen("lastmod", sv, sizeof(sv));
    CHECK(strstr(sv, "|Tue, 01 Dec 2026 10:00:00 GMT|206") != NULL, "  If-Range sent Last-Modified");
    resume_case(dir, "novalid", 1, "resume without validators: total matches, 206 appended");
    seen("novalid", sv, sizeof(sv));
    CHECK(strstr(sv, "||206") != NULL, "  no If-Range without a validator");
    resume_case(dir, "norange", 0, "server ignores Range: 200, restarted, file correct");
    resume_case(dir, "changing", 0, "ETag changed: If-Range mismatch, 200, restarted");
    seen("changing", sv, sizeof(sv));
    CHECK(strstr(sv, "|\"c1\"|200") != NULL, "  old ETag sent, whole file came back");

    /* 206 whose start is not N: discard and start over once */
    dl_paths(dir, "badstart.bin", path, part, meta);
    interrupt_at_1mb("badstart", path, &have);
    snprintf(url, sizeof(url), "%s/r/badstart", base);
    r = http_download(url, path, 5, NULL, PF_DL_RESUME, NULL, NULL);
    seen("badstart", sv, sizeof(sv));
    CHECK(r && !r->error[0] && r->restarted && !r->resumed && file_is_pattern(path, DL_SIZE) &&
          !exists(part) && strstr(sv, "||200|3"),
          "Content-Range start != N: discarded, restarted, file correct");
    printf("        server saw \"%s\"\n", sv);
    http_response_free(r);
    unlink(path);

    /* 416 for a .part that is already complete */
    dl_paths(dir, "complete.bin", path, part, meta);
    make_part(part, meta, DL_SIZE, "\"v1\"", (long long)DL_SIZE);
    snprintf(url, sizeof(url), "%s/r/etag", base);
    r = http_download(url, path, 5, NULL, PF_DL_RESUME, NULL, NULL);
    seen("etag", sv, sizeof(sv));
    CHECK(r && !r->error[0] && r->status_code == 200 && r->download_bytes == DL_SIZE &&
          file_is_pattern(path, DL_SIZE) && !exists(part) && !exists(meta) && strstr(sv, "|416|"),
          "416 for a complete .part: finished without the body");
    http_response_free(r);
    unlink(path);

    /* 416 for a .part whose saved total is wrong: start over */
    make_part(part, meta, DL_SIZE + 10, "\"v1\"", (long long)DL_SIZE + 10);
    r = http_download(url, path, 5, NULL, PF_DL_RESUME, NULL, NULL);
    CHECK(r && !r->error[0] && r->restarted && file_is_pattern(path, DL_SIZE),
          "416 for a .part that is not the file: restarted");
    http_response_free(r);
    unlink(path);

    /* Connection dropped mid-body: .part survives, resume completes */
    dl_paths(dir, "drop.bin", path, part, meta);
    snprintf(url, sizeof(url), "%s/r/drop", base);
    r = http_download(url, path, 5, NULL, 0, NULL, NULL);
    have = 0;
    CHECK(r && r->error[0] && exists(part) && exists(meta) && !exists(path) &&
          pf_download_partial(path, &have, NULL) == 1 && have == 1024 * 1024,
          "dropped connection: error, 1 MB .part kept");
    if (r) printf("        error: %s\n", r->error);
    http_response_free(r);
    r = http_download(url, path, 5, NULL, PF_DL_RESUME, NULL, NULL);
    CHECK(r && !r->error[0] && r->resumed && file_is_pattern(path, DL_SIZE) && !exists(part),
          "dropped connection: resume completes the file");
    http_response_free(r);
    unlink(path);

    /* PF_DL_DISCARD */
    dl_paths(dir, "discard.bin", path, part, meta);
    make_part(part, meta, 1000, "\"zzz\"", 5);
    CHECK(pf_download_partial(path, &have, NULL) == 1 && have == 1000, "pf_download_partial: before");
    r = http_download(url, path, 5, NULL, 0, NULL, NULL);
    CHECK(r && r->error[0] && exists(part), "old partial without a flag: refused");
    http_response_free(r);
    snprintf(url, sizeof(url), "%s/r/etag", base);
    r = http_download(url, path, 5, NULL, PF_DL_DISCARD, NULL, NULL);
    CHECK(r && !r->error[0] && !r->resumed && file_is_pattern(path, DL_SIZE) && !exists(part) &&
          !exists(meta) && pf_download_partial(path, NULL, NULL) == 0,
          "PF_DL_DISCARD: old partial dropped, fresh download");
    http_response_free(r);
    unlink(path);

    /* .part without .meta is not resumable; RESUME starts it over */
    make_part(part, meta, 1000, "\"v1\"", (long long)DL_SIZE);
    unlink(meta);
    CHECK(pf_download_partial(path, NULL, NULL) == 0, "pf_download_partial: no .meta, not resumable");
    r = http_download(url, path, 5, NULL, PF_DL_RESUME, NULL, NULL);
    CHECK(r && !r->error[0] && file_is_pattern(path, DL_SIZE) && !exists(part),
          "PF_DL_RESUME with no usable .meta: starts over");
    http_response_free(r);
    unlink(path);

    /* PF_DL_RESUME with nothing to resume: a normal download */
    r = http_download(url, path, 5, NULL, PF_DL_RESUME, NULL, NULL);
    CHECK(r && !r->error[0] && !r->resumed && !r->restarted && file_is_pattern(path, DL_SIZE),
          "PF_DL_RESUME with no .part: normal download");
    http_response_free(r);
    unlink(path);
}

/* ---- a download on another thread while pages load ---- */

typedef struct {
    char url[256], path[600];
    pthread_mutex_t mu;
    unsigned long long got;
    int done;
    HttpResponse *r;
} BgDl;

static void bg_progress(void *ctx, unsigned long long got, long long total) {
    BgDl *b = (BgDl *)ctx;
    (void)total;
    pthread_mutex_lock(&b->mu);
    b->got = got;
    pthread_mutex_unlock(&b->mu);
}

static void *bg_download(void *arg) {
    BgDl *b = (BgDl *)arg;
    HttpResponse *r = http_download(b->url, b->path, 5, NULL, 0, bg_progress, b);
    pthread_mutex_lock(&b->mu);
    b->r = r;
    b->done = 1;
    pthread_mutex_unlock(&b->mu);
    return NULL;
}

static double now_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

static void test_concurrency(const char *dir) {
    BgDl b;
    pthread_t t;
    double t0, slowest = 0;
    int i, ok = 1, done_early, started = 0;
    size_t page_len = strlen("<html><head><title>T</title></head><body><p>") + 20000 +
                      strlen("</p></body></html>");
    memset(&b, 0, sizeof(b));
    pthread_mutex_init(&b.mu, NULL);
    snprintf(b.url, sizeof(b.url), "%s/dl-trickle", base);
    snprintf(b.path, sizeof(b.path), "%s/trickle.bin", dir);
    t0 = now_s();
    pthread_create(&t, NULL, bg_download, &b);
    while (!started && now_s() - t0 < 5) {      /* until the body is flowing */
        usleep(20 * 1000);
        pthread_mutex_lock(&b.mu);
        started = b.got > 0;
        pthread_mutex_unlock(&b.mu);
    }
    for (i = 0; i < 5; i++) {
        double s = now_s();
        HttpResponse *r = get(i % 2 ? "/gzip" : "/cl");
        double d = now_s() - s;
        if (!r || r->status_code != 200 || r->body_len != page_len) ok = 0;
        if (d > slowest) slowest = d;
        http_response_free(r);
    }
    pthread_mutex_lock(&b.mu);
    done_early = b.done;
    pthread_mutex_unlock(&b.mu);
    pthread_join(t, NULL);
    CHECK(started && ok && slowest < 0.3 && !done_early,
          "5 page fetches complete while a download runs on another thread");
    printf("        slowest fetch %.3f s; download took %.2f s\n", slowest, now_s() - t0);
    CHECK(b.r && !b.r->error[0] && b.r->download_bytes == 2 * 1024 * 1024 &&
          file_is_pattern(b.path, 2 * 1024 * 1024), "background download correct");
    http_response_free(b.r);
    unlink(b.path);
    pthread_mutex_destroy(&b.mu);
}

int main(int argc, char **argv) {
    HttpResponse *r;
    size_t page_len = strlen("<html><head><title>T</title></head><body><p>") + 20000 +
                      strlen("</p></body></html>");
    int c0, c1;

    snprintf(base, sizeof(base), "http://127.0.0.1:%s", argc > 1 ? argv[1] : "8765");
    if (argc > 2 && strcmp(argv[2], "concurrency") == 0) {   /* for a -fsanitize=thread build */
        char dir[512];
        const char *tmp = getenv("TMPDIR");
        snprintf(dir, sizeof(dir), "%s/pf_dl.XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
        if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
        test_concurrency(dir);
        rmdir(dir);
        http_close_idle();
        printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
        return fails ? 1 : 0;
    }

    {   /* URL helpers (no network) */
        char o[2048];
        CHECK(pf_url_bar("example.com", o, sizeof(o)) == 0 && !strcmp(o, "https://example.com"),
              "url bar: bare host gets https://");
        CHECK(pf_url_bar("  http://info.cern.ch  ", o, sizeof(o)) == 0 && !strcmp(o, "http://info.cern.ch"),
              "url bar: URL kept, spaces trimmed");
        CHECK(pf_url_bar("power mac g5", o, sizeof(o)) == 1 &&
              !strcmp(o, "https://html.duckduckgo.com/html/?q=power+mac+g5"), "url bar: words are a search");
        CHECK(pf_url_bar("tiger", o, sizeof(o)) == 1, "url bar: one word without a dot is a search");
        CHECK(pf_url_bar("c++ & caf\xc3\xa9", o, sizeof(o)) == 1 &&
              !strcmp(o, "https://html.duckduckgo.com/html/?q=c%2B%2B+%26+caf%C3%A9"), "url bar: search encoded");
        CHECK(pf_url_bar("localhost:8080/x", o, sizeof(o)) == 0, "url bar: localhost is a URL");
        CHECK(pf_url_bar("   ", o, sizeof(o)) == -1, "url bar: empty");
        CHECK(pf_unwrap_redirect("https://duckduckgo.com/l/?uddg=https%3A%2F%2Fen.wikipedia.org%2Fwiki%2FPower_Mac_G5&rut=ab",
                                 o, sizeof(o)) == 1 && !strcmp(o, "https://en.wikipedia.org/wiki/Power_Mac_G5"),
              "DuckDuckGo click redirect unwrapped");
        CHECK(pf_unwrap_redirect("https://www.google.com/url?q=https://example.com/a%3Fb%3D1&sa=U", o, sizeof(o)) == 1 &&
              !strcmp(o, "https://example.com/a?b=1"), "Google click redirect unwrapped");
        CHECK(pf_unwrap_redirect("https://duckduckgo.com/l/?uddg=javascript%3Aalert(1)", o, sizeof(o)) == 0,
              "unwrap refuses non-http targets");
        CHECK(pf_unwrap_redirect("https://evilduckduckgo.com/l/?uddg=https%3A%2F%2Fx.com", o, sizeof(o)) == 0,
              "unwrap only for the real domain");
        CHECK(pf_lite_rewrite("https://www.cnn.com/2026/12/04/asia/story", o, sizeof(o)) == 1 &&
              !strcmp(o, "https://lite.cnn.com/2026/12/04/asia/story"), "CNN article -> lite.cnn.com");
        CHECK(pf_lite_rewrite("https://www.npr.org/2026/12/05/nx-s1-6065496/some-slug", o, sizeof(o)) == 1 &&
              !strcmp(o, "https://text.npr.org/nx-s1-6065496"), "NPR story -> text.npr.org by ID");
        CHECK(pf_lite_rewrite("https://www.npr.org/", o, sizeof(o)) == 1 && !strcmp(o, "https://text.npr.org/"),
              "NPR front page");
        CHECK(pf_lite_rewrite("https://www.npr.org/sections/news/", o, sizeof(o)) == 0, "NPR section: no lite page");
        CHECK(pf_lite_rewrite("https://lite.cnn.com/", o, sizeof(o)) == 0 &&
              pf_lite_rewrite("https://en.wikipedia.org/", o, sizeof(o)) == 0, "others untouched");
    }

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

    r = get("/setcookie-redir");
    CHECK(r && r->status_code == 200 && r->body && strcmp(r->body, "a=1; b=2") == 0,
          "cookies set on a redirect are sent to its target");
    if (r) printf("        Cookie header seen by server: \"%s\"\n", r->body ? r->body : "");
    http_response_free(r);
    {
        char url[256];
        snprintf(url, sizeof(url), "%s/echo-cookie", base);
        r = http_fetch_opts(url, 5, NULL, PF_FETCH_NO_COOKIES | PF_FETCH_IMAGE);
        CHECK(r && r->body && r->body_len == 0, "image fetches send no cookies");
        http_response_free(r);
    }

    /* ---- POST ---- */
    {
        char url[256];
        const char *form = "name=Power+Mac&cpu=G5%2Fdual";
        snprintf(url, sizeof(url), "%s/post-echo", base);
        r = http_post(url, 5, NULL, 0, "application/x-www-form-urlencoded", form, strlen(form));
        CHECK(r && r->status_code == 200 && r->body &&
              strcmp(r->body, "POST|application/x-www-form-urlencoded|name=Power+Mac&cpu=G5%2Fdual") == 0,
              "POST: body and Content-Type round trip");
        if (r) printf("        server saw \"%s\"\n", r->body ? r->body : "");
        CHECK(r && !r->reused, "POST goes out on a new connection, not the kept-alive one");
        http_response_free(r);

        r = get("/cl");
        CHECK(r && r->status_code == 200 && r->reused, "GET after a POST reuses the POST's connection");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/post-echo", base);
        r = http_post(url, 5, NULL, 0, "text/plain", NULL, 0);
        CHECK(r && r->body && strcmp(r->body, "POST|text/plain|") == 0, "POST with an empty body");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/post-echo", base);
        r = http_post(url, 5, NULL, 0, "text/plain\r\nX-Evil: 1", "a", 1);
        CHECK(r && r->status_code == -1 && r->error[0], "POST: CR/LF in Content-Type refused");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/post-303", base);
        r = http_post(url, 5, NULL, 0, "text/plain", "x=1", 3);
        CHECK(r && r->status_code == 200 && r->redirect_count == 1 && r->body &&
              strcmp(r->body, "GET||") == 0 && strstr(r->final_url, "/post-echo"),
              "303 after POST: target loaded with GET, no body");
        if (r) printf("        server saw \"%s\"\n", r->body ? r->body : "");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/post-302", base);
        r = http_post(url, 5, NULL, 0, "text/plain", "x=1", 3);
        CHECK(r && r->body && strcmp(r->body, "GET||") == 0, "302 after POST: GET, as browsers do");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/post-307", base);
        r = http_post(url, 5, NULL, 0, "text/plain", "x=1", 3);
        CHECK(r && r->status_code == 200 && r->body && strcmp(r->body, "POST|text/plain|x=1") == 0,
              "307 after POST: POST repeated with the same body");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/post-setcookie", base);
        r = http_post(url, 5, NULL, 0, NULL, "q=1", 3);
        CHECK(r && r->status_code == 200, "POST with default Content-Type");
        http_response_free(r);
        r = get("/echo-cookie");
        CHECK(r && r->body && strstr(r->body, "posted=yes"), "cookie set by a POST response is stored");
        if (r) printf("        Cookie header seen by server: \"%s\"\n", r->body ? r->body : "");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/post-echo", base);
        r = http_post(url, 5, NULL, PF_FETCH_NO_COOKIES, "text/plain", "z", 1);
        CHECK(r && r->status_code == 200, "POST with PF_FETCH_NO_COOKIES");
        http_response_free(r);
    }

    /* ---- not a page ---- */
    {
        char url[256];
        CHECK(pf_is_displayable("text/html") && pf_is_displayable("TEXT/HTML; charset=utf-8") &&
              pf_is_displayable("application/xhtml+xml") && pf_is_displayable("text/plain") &&
              pf_is_displayable("text/xml") && pf_is_displayable("application/xml") &&
              pf_is_displayable("application/json;charset=utf-8") && pf_is_displayable("text/css") &&
              pf_is_displayable("") && pf_is_displayable("  ") && pf_is_displayable(NULL),
              "pf_is_displayable: pages");
        CHECK(!pf_is_displayable("application/zip") && !pf_is_displayable("application/octet-stream") &&
              !pf_is_displayable("image/png") && !pf_is_displayable("application/pdf") &&
              !pf_is_displayable("application/jsonx") && !pf_is_displayable("application/xml-dtd"),
              "pf_is_displayable: not pages");

        snprintf(url, sizeof(url), "%s/zip", base);
        c0 = connections();
        r = http_fetch_opts(url, 5, NULL, PF_FETCH_PAGE);
        CHECK(r && r->status_code == 200 && r->not_page && r->body && r->body_len == 0 &&
              r->body[0] == '\0' && strcmp(r->content_type, "application/zip") == 0 &&
              strstr(r->final_url, "/zip") && r->headers && !r->error[0],
              "PF_FETCH_PAGE: zip not read, not_page=1, body empty");
        http_response_free(r);
        r = get("/cl");
        CHECK(r && r->status_code == 200 && r->body_len == page_len && !r->reused,
              "next fetch to the same host works on a new connection");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/attach-html", base);
        r = http_fetch_opts(url, 5, NULL, PF_FETCH_PAGE);
        CHECK(r && r->not_page && r->body_len == 0, "Content-Disposition: attachment on text/html is not a page");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/cl", base);
        r = http_fetch_opts(url, 5, NULL, PF_FETCH_PAGE);
        CHECK(r && !r->not_page && r->body_len == page_len, "PF_FETCH_PAGE: an HTML page is read");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/json", base);
        r = http_fetch_opts(url, 5, NULL, PF_FETCH_PAGE);
        CHECK(r && !r->not_page && r->body_len == 7, "PF_FETCH_PAGE: JSON (mixed case) is shown");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/chunked", base);
        r = http_fetch_opts(url, 5, NULL, PF_FETCH_PAGE);
        CHECK(r && !r->not_page && r->body_len == page_len, "PF_FETCH_PAGE: no Content-Type is a page");
        http_response_free(r);

        snprintf(url, sizeof(url), "%s/redir", base);
        r = http_fetch_opts(url, 5, NULL, PF_FETCH_PAGE);
        CHECK(r && !r->not_page && r->redirect_count == 1 && r->body_len == page_len,
              "PF_FETCH_PAGE: redirects still followed");
        http_response_free(r);

        r = get("/zip");
        CHECK(r && !r->not_page && r->body_len == 3 * 1024 * 1024, "without the flag, the zip is read");
        http_response_free(r);
    }

    /* ---- file names ---- */
    {
        char o[256], s8[8];
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"report 2026.pdf\"\n",
                                   "http://x/y", o, sizeof(o)) == 0 && !strcmp(o, "report 2026.pdf"),
              "filename: quoted");
        CHECK(pf_download_filename("Content-Type: x\ncontent-disposition: attachment; filename=plain.zip; size=3\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "plain.zip"), "filename: token");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"fallback.txt\"; "
                                   "filename*=UTF-8''caf%C3%A9%20menu.txt\n", NULL, o, sizeof(o)) == 0 &&
              !strcmp(o, "caf\xc3\xa9 menu.txt"), "filename*: UTF-8 percent-decoded, preferred");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename*=iso-8859-1'en'%E9t%E9.txt\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "\xc3\xa9t\xc3\xa9.txt"),
              "filename*: ISO-8859-1 to UTF-8");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"a\\\"b.txt\"\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "a\"b.txt"), "filename: quoted escape");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"../../etc/passwd\"\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "passwd"), "filename: ../../etc/passwd -> passwd");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"C:\\\\x\\\\y.zip\"\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "y.zip"), "filename: C:\\x\\y.zip -> y.zip");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=C:\\x\\y.zip\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "y.zip"), "filename: unquoted backslashes");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\".bashrc\"\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "bashrc"), "filename: no leading dot");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"a:b\tc.txt\"\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "a_b_c.txt"), "filename: ':' and controls -> _");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"\"\n",
                                   "http://h/", o, sizeof(o)) == 0 && !strcmp(o, "download"), "filename: empty -> download");
        CHECK(pf_download_filename(NULL, NULL, o, sizeof(o)) == 0 && !strcmp(o, "download"), "filename: nothing -> download");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"..\"\n",
                                   NULL, o, sizeof(o)) == 0 && !strcmp(o, "download"), "filename: \"..\" -> download");
        CHECK(pf_download_filename("Content-Type: application/zip\n",
                                   "https://example.com/files/Tiger%20Pack.zip?token=abc#frag", o, sizeof(o)) == 0 &&
              !strcmp(o, "Tiger Pack.zip"), "filename from URL: decoded, query and fragment stripped");
        CHECK(pf_download_filename("", "https://example.com/a/..%2F..%2Fetc%2Fpasswd", o, sizeof(o)) == 0 &&
              !strcmp(o, "passwd"), "filename from URL: encoded traversal -> passwd");
        CHECK(pf_download_filename("", "https://example.com/?q=1", o, sizeof(o)) == 0 &&
              !strcmp(o, "download"), "filename from URL: no segment -> download");
        CHECK(pf_download_filename("", "https://example.com", o, sizeof(o)) == 0 &&
              !strcmp(o, "download"), "filename from URL: host only -> download");
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"averyverylongname.tar.gz\"\n",
                                   NULL, s8, sizeof(s8)) == 0 && !strcmp(s8, "aver.gz"),
              "filename: long name cut, extension kept");
        if (1) printf("        cut to \"%s\"\n", s8);
        CHECK(pf_download_filename("Content-Disposition: attachment; filename=\"\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9.zip\"\n",
                                   NULL, s8, sizeof(s8)) == 0 && !strcmp(s8, "\xc3\xa9.zip"),
              "filename: cut does not split a UTF-8 character");
        CHECK(pf_download_filename(NULL, NULL, NULL, 10) == -1 && pf_download_filename(NULL, NULL, o, 0) == -1,
              "filename: bad args");
    }

    /* ---- downloads ---- */
    {
        char dir[512], path[600], part[620], url[256];
        const char *tmp = getenv("TMPDIR");
        Prog pg;
        snprintf(dir, sizeof(dir), "%s/pf_dl.XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
        if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }

        memset(&pg, 0, sizeof(pg));
        snprintf(path, sizeof(path), "%s/a.bin", dir);
        snprintf(part, sizeof(part), "%s.part", path);
        snprintf(url, sizeof(url), "%s/dl-cl", base);
        r = http_download(url, path, 5, NULL, 0, on_progress, &pg);
        CHECK(r && r->status_code == 200 && !r->error[0] && r->download_bytes == DL_SIZE &&
              r->body && r->body[0] == '\0' && strcmp(r->content_type, "application/octet-stream") == 0,
              "download: 3 MB with Content-Length");
        if (r && r->error[0]) printf("        error: %s\n", r->error);
        CHECK(file_is_pattern(path, DL_SIZE) && !exists(part), "download: file complete and correct, no .part left");
        CHECK(pg.calls >= 2 && pg.last_got == DL_SIZE && pg.total == (long long)DL_SIZE && pg.monotonic,
              "download: progress reported, ends at total");
        printf("        progress calls: %d\n", pg.calls);
        http_response_free(r);

        r = http_download(url, path, 5, NULL, 0, NULL, NULL);
        CHECK(r && r->status_code == -1 && strstr(r->error, "exists") && file_is_pattern(path, DL_SIZE) &&
              !exists(part), "download: existing path refused, file untouched");
        http_response_free(r);

        memset(&pg, 0, sizeof(pg));
        snprintf(path, sizeof(path), "%s/b.bin", dir);
        snprintf(url, sizeof(url), "%s/dl-chunked", base);
        r = http_download(url, path, 5, NULL, 0, on_progress, &pg);
        CHECK(r && r->status_code == 200 && !r->error[0] && r->download_bytes == DL_SIZE &&
              file_is_pattern(path, DL_SIZE) && pg.total == -1 && pg.last_got == DL_SIZE,
              "download: chunked (total unknown)");
        http_response_free(r);

        snprintf(path, sizeof(path), "%s/c.bin", dir);
        snprintf(url, sizeof(url), "%s/dl-redir", base);
        r = http_download(url, path, 5, NULL, 0, NULL, NULL);
        CHECK(r && r->status_code == 200 && r->redirect_count == 1 && strstr(r->final_url, "/dl-cl") &&
              file_is_pattern(path, DL_SIZE), "download: redirect followed, redirect body not saved");
        http_response_free(r);

        snprintf(path, sizeof(path), "%s/d.bin", dir);
        snprintf(url, sizeof(url), "%s/dl-gzip", base);
        r = http_download(url, path, 5, NULL, 0, NULL, NULL);
        CHECK(r && r->status_code == 200 && r->download_bytes == 100000 && file_is_pattern(path, 100000),
              "download: asks for identity, saves the file's own bytes");
        http_response_free(r);

        snprintf(path, sizeof(path), "%s/e.bin", dir);
        snprintf(part, sizeof(part), "%s.part", path);
        snprintf(url, sizeof(url), "%s/nope", base);
        r = http_download(url, path, 5, NULL, 0, NULL, NULL);
        CHECK(r && r->status_code == 404 && r->error[0] && !exists(path) && !exists(part),
              "download: 404 is an error, nothing left on disk");
        http_response_free(r);

        {
            pthread_t t;
            time_t t0 = time(NULL);
            snprintf(path, sizeof(path), "%s/f.bin", dir);
            snprintf(part, sizeof(part), "%s.part", path);
            snprintf(url, sizeof(url), "%s/dl-slow", base);
            stop_flag = 0;
            pthread_create(&t, NULL, press_stop, NULL);
            r = http_download(url, path, 5, &stop_flag, 0, NULL, NULL);
            pthread_join(t, NULL);
            CHECK(r && r->status_code == -1 && strcmp(r->error, "Stopped") == 0 && exists(part) &&
                  !exists(path) && time(NULL) - t0 <= 4, "download: Stop mid-way keeps the .part to resume");
            if (r) printf("        error=\"%s\", %llu bytes before Stop\n", r->error, r->download_bytes);
            http_response_free(r);
            stop_flag = 0;
            unlink(part);
            strcat(part, ".meta");
            unlink(part);
        }

        {   /* a leftover .part is not overwritten either */
            FILE *f;
            snprintf(path, sizeof(path), "%s/g.bin", dir);
            snprintf(part, sizeof(part), "%s.part", path);
            f = fopen(part, "w");
            if (f) { fputs("keep", f); fclose(f); }
            snprintf(url, sizeof(url), "%s/dl-cl", base);
            r = http_download(url, path, 5, NULL, 0, NULL, NULL);
            CHECK(r && r->status_code == -1 && r->error[0] && exists(part) && !exists(path),
                  "download: existing .part refused without RESUME/DISCARD");
            http_response_free(r);
            unlink(part);
        }

        r = get("/cl");
        CHECK(r && r->status_code == 200 && r->body_len == page_len, "page fetch after downloads still works");
        http_response_free(r);

        r = http_download(NULL, "/x", 5, NULL, 0, NULL, NULL);
        CHECK(r && r->status_code == -1 && r->error[0] && r->body, "download: bad args");
        http_response_free(r);

        {
            const char *names[] = { "a.bin", "b.bin", "c.bin", "d.bin" };
            size_t k;
            for (k = 0; k < sizeof(names) / sizeof(names[0]); k++) {
                snprintf(path, sizeof(path), "%s/%s", dir, names[k]);
                unlink(path);
            }
        }
        test_resume(dir);
        test_concurrency(dir);
        rmdir(dir);
    }

    r = http_fetch("http://127.0.0.1:1/", 5);
    CHECK(r && r->status_code == -1 && r->error[0], "connection refused reported");
    http_response_free(r);

    http_close_idle();
    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
