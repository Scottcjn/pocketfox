/*
 * pocketfox_http.h — HTTP client with redirect following and chunked decoding
 * For Mac OS X Tiger PowerPC (gcc-4.0, C99)
 */

#ifndef POCKETFOX_HTTP_H
#define POCKETFOX_HTTP_H

#include <stddef.h>

/* Forward declare SSL type */
typedef struct PocketFoxSSL PocketFoxSSL;

/* HTTP response structure */
typedef struct {
    int   status_code;       /* 200, 301, 404, etc. */
    char *headers;           /* Raw HTTP headers (null-terminated) */
    char *body;              /* Decoded body (null-terminated) */
    size_t body_len;         /* Body length in bytes */
    char  final_url[2048];   /* URL after all redirects */
    char  content_type[128]; /* Content-Type header value */
    int   redirect_count;    /* How many redirects followed */
    char  error[512];        /* Error message if failed */
    size_t wire_len;         /* Body bytes received (before decompression) */
    int   reused;            /* 1: sent on a kept-alive connection */
    int   tls_resumed;       /* 1: new TLS connection resumed a saved session */
    int   truncated;         /* 1: body hit the size cap and was cut */
} HttpResponse;

/* Fetch a URL, following up to max_redirects redirects.
 * Handles both HTTP and HTTPS, chunked transfer encoding,
 * and Content-Length.
 * Caller must free the response with http_response_free(). */
HttpResponse *http_fetch(const char *url, int max_redirects);

/* As http_fetch, but gives up within about a second once *cancel becomes
 * nonzero (error "Stopped"). Safe to call from any thread: fetches are
 * serialized, and a fetch waiting for the lock waits for the one before. */
HttpResponse *http_fetch_cancellable(const char *url, int max_redirects,
                                     volatile const int *cancel);

/* Flags for http_fetch_opts */
#define PF_FETCH_NO_COOKIES 1u   /* send and store no cookies */
#define PF_FETCH_IMAGE      2u   /* Accept: image formats this Mac can decode */
HttpResponse *http_fetch_opts(const char *url, int max_redirects,
                              volatile const int *cancel, unsigned flags);

/* Close the kept-alive connection, if any (e.g. at quit, which also saves
 * its TLS session). */
void http_close_idle(void);

/* Free an HttpResponse */
void http_response_free(HttpResponse *resp);

/* URL parser (shared) */
typedef struct {
    char scheme[16];
    char host[256];
    int  port;
    char path[2048];
} PfURL;

int pf_parse_url(const char *url, PfURL *out);

/* Resolve a link or redirect target (ref) against the page URL (base),
 * following RFC 3986 section 5.2: handles absolute, //host, /path, ?query,
 * relative paths with ./ and ../, and drops #fragments. Writes an absolute
 * http(s) URL into out. Returns:
 *   PF_URL_OK           out holds the URL to fetch
 *   PF_URL_SAME_DOC     ref is empty or only a #fragment: nothing to fetch
 *   PF_URL_UNSUPPORTED  not http/https (mailto:, javascript:, ...), or too long */
#define PF_URL_OK           1
#define PF_URL_SAME_DOC     2
#define PF_URL_UNSUPPORTED  0
int pf_resolve_url(const char *base, const char *ref, char *out, size_t outsz);

/* What to load for text typed in the URL bar: a URL (scheme added if
 * missing; returns 0) or a DuckDuckGo search for it (returns 1). -1 if
 * empty or too long for out. */
int pf_url_bar(const char *typed, char *out, size_t outsz);

/* If url is a search engine's click-tracking redirect (DuckDuckGo /l/?uddg=,
 * Google /url?q=), write the real http(s) destination to out and return 1:
 * one less HTTPS request per click. Else 0. */
int pf_unwrap_redirect(const char *url, char *out, size_t outsz);

/* If url has a much lighter text-only edition (CNN -> lite.cnn.com, NPR ->
 * text.npr.org), write its URL to out and return 1. Else 0. */
int pf_lite_rewrite(const char *url, char *out, size_t outsz);

#endif /* POCKETFOX_HTTP_H */
