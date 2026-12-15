/* SPDX-License-Identifier: MIT
 * fetch_bench — measure what keep-alive, TLS session resumption and gzip
 * save, using the browser's own HTTP/TLS code. For each URL:
 *   cold     new connection, full TLS handshake (certificate verified)
 *   reuse    same page again on the kept-alive connection
 *   resume   new connection that resumes the saved TLS session
 * CPU is this process's user+system time for the fetch.
 * Build (on the Mac): see tests/README or build_browser.sh flags, plus -lz.
 */
#include "../pocketfox_http.h"
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/time.h>

extern int pocketfox_ssl_init(void);
extern void pocketfox_ssl_stats(unsigned long *full, unsigned long *resumed);

static double cpu_s(void) {
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_utime.tv_usec / 1e6 + u.ru_stime.tv_sec + u.ru_stime.tv_usec / 1e6;
}
static double wall_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static void one(const char *label, const char *url) {
    double c0 = cpu_s(), w0 = wall_s();
    HttpResponse *r = http_fetch(url, 10);
    double c = cpu_s() - c0, w = wall_s() - w0;
    if (!r || r->status_code < 0) {
        printf("  %-7s FAILED: %s\n", label, r ? r->error : "NULL");
    } else {
        printf("  %-7s HTTP %d  %7lu B page  %7lu B wire  cpu %5.3f s  wall %5.2f s  %s%s%s\n",
               label, r->status_code, (unsigned long)r->body_len, (unsigned long)r->wire_len,
               c, w, r->reused ? "same-connection " : "",
               r->tls_resumed ? "tls-resumed " : "", r->error[0] ? r->error : "");
    }
    http_response_free(r);
}

int main(int argc, char **argv) {
    int i;
    unsigned long full, resumed;
    if (pocketfox_ssl_init() != 0) return 1;
    for (i = 1; i < argc; i++) {
        printf("%s\n", argv[i]);
        one("cold", argv[i]);
        one("reuse", argv[i]);
        http_close_idle();          /* saves the TLS session */
        one("resume", argv[i]);
        http_close_idle();
    }
    pocketfox_ssl_stats(&full, &resumed);
    printf("TLS handshakes: %lu full, %lu resumed\n", full, resumed);
    return 0;
}
