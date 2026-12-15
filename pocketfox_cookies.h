/* SPDX-License-Identifier: MIT
 * pocketfox_cookies — an HTTP cookie jar (RFC 6265), so sites that need a
 * cookie to show a page, remember a setting or keep a login work.
 *
 * Only what a browser without JavaScript needs: cookies are set by
 * Set-Cookie headers and sent on page requests. Image requests made by
 * PocketFox send none (no third-party tracking through images).
 *
 * Public-suffix protection uses a short built-in list (co.uk, github.io,
 * ...), not the full Public Suffix List: a cookie scoped to a listed
 * suffix, or to a bare top-level domain, is refused.
 *
 * Thread-safe (one internal lock).
 */
#ifndef POCKETFOX_COOKIES_H
#define POCKETFOX_COOKIES_H

#include <stddef.h>
#include <time.h>

#define PF_COOKIES_MAX         300
#define PF_COOKIES_PER_DOMAIN  50
#define PF_COOKIE_MAX_BYTES    4096   /* name + value */

/* Store the cookie from one Set-Cookie header value received from host
 * for a request to path (the URL path, query not included) over https
 * (1) or http (0). Returns 1 stored, 0 deleted, -1 refused. */
int pf_cookies_set(const char *host, const char *path, int https,
                   const char *set_cookie, time_t now);

/* Write "a=1; b=2" for a request to host/path into out (empty string if
 * none). Returns the number of cookies written. */
int pf_cookies_header(const char *host, const char *path, int https, time_t now,
                      char *out, size_t outsz);

/* Persistent (non-session) cookies to and from a file, created mode 0600.
 * Return the number of cookies written or read, -1 on error. */
int pf_cookies_save(const char *file, time_t now);
int pf_cookies_load(const char *file, time_t now);

size_t pf_cookies_count(void);
void   pf_cookies_clear(void);

/* Parse an HTTP date (RFC 6265 section 5.1.1). Returns -1 if invalid. */
time_t pf_cookie_parse_date(const char *s);

#endif
