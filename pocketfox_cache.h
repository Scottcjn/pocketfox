/* SPDX-License-Identifier: MIT
 * pocketfox_cache — recently visited pages, kept zlib-compressed in RAM.
 *
 * Back, Forward, Reader-mode toggles and View Source show a page again
 * from here instead of fetching it: no network, no TLS handshake, no
 * decryption. HTML compresses 4-8x, so a dozen pages cost about what one
 * or two uncompressed pages would. Least recently used pages go first.
 *
 * Not thread-safe: use from one thread (the GUI's main thread).
 */
#ifndef POCKETFOX_CACHE_H
#define POCKETFOX_CACHE_H

#include <stddef.h>
#include "pocketfox_http.h"

#define PF_CACHE_MAX_PAGES 24
#define PF_CACHE_MAX_BYTES (4u * 1024u * 1024u)   /* compressed, all pages */

/* Store a successful (status 200) response under its final URL and, if
 * different, the URL that was asked for. Returns 0 if stored. */
int pf_cache_put(const char *requested_url, const HttpResponse *resp);

/* A copy of a cached page as a new HttpResponse (free it with
 * http_response_free), or NULL if not cached. */
HttpResponse *pf_cache_get(const char *url);

/* Pages held and their compressed and original sizes. */
void pf_cache_stats(size_t *pages, size_t *compressed, size_t *original);

void pf_cache_clear(void);

#endif
