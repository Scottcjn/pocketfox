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
    int   not_page;          /* 1: PF_FETCH_PAGE and not displayable; body not read */
    unsigned long long download_bytes;  /* http_download: bytes in the file (or .part) */
    int   resumed;           /* http_download: appended to an existing .part */
    int   restarted;         /* http_download: an old .part was dropped, started over */
    long long download_total; /* http_download: full size, -1 unknown */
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
#define PF_FETCH_PAGE       4u   /* stop at the headers if it is not a page */
HttpResponse *http_fetch_opts(const char *url, int max_redirects,
                              volatile const int *cancel, unsigned flags);

/* PF_FETCH_PAGE: if the final response's Content-Type is not displayable
 * (pf_is_displayable) or Content-Disposition says attachment, the body is
 * not read, the connection is closed, and the response comes back with
 * status, headers, final_url and content_type set, body "" and not_page 1.
 * Redirects and 204/304 are never "not a page". */

/* 1 if a page with this Content-Type can be shown: any text/ type,
 * application/xhtml+xml, application/xml, application/json, or no type at
 * all. Case-insensitive; parameters (";charset=...") ignored. */
int pf_is_displayable(const char *content_type);

/* POST body (with Content-Type and Content-Length), cookies as for
 * http_fetch_opts. 301/302/303 are followed with a GET and no body; 307/308
 * repeat the POST. A POST always goes out on a new connection (never on a
 * kept-alive one, which the server may have closed), and is never resent
 * on its own: a duplicate form submission is worse than an error. */
HttpResponse *http_post(const char *url, int max_redirects,
                        volatile const int *cancel, unsigned flags,
                        const char *content_type, const char *body, size_t body_len);

/* Download progress: got bytes so far of total (-1 if unknown). */
typedef void (*PfProgressFn)(void *ctx, unsigned long long got, long long total);

/* Save url's body to path, following redirects and sending cookies, with
 * Accept-Encoding: identity (the file's own bytes). Success: error[0] is
 * '\0' and status_code is 2xx (200 when the server's 416 confirmed an
 * already-complete .part). Never overwrites path (error if it exists).
 *
 * Streams to "<path>.part" (mode 0644) with a sidecar "<path>.part.meta"
 * (lines: final URL, ETag, Last-Modified, total or -1), renamed to path and
 * the .meta deleted when complete. On Stop or a network error the .part
 * and .meta are KEPT for resuming; they are deleted on a disk error, when
 * nothing was received, or when the server shows the file changed.
 *
 * dl_flags: PF_DL_RESUME continues an existing .part (Range: bytes=N- with
 * If-Range: strong ETag, else Last-Modified; without either, only a
 * Content-Range total equal to the saved one is trusted). A 200 reply
 * starts over (restarted 1); a 206 whose start or total does not match, or
 * a 416 for an incomplete .part, discards it and starts over once.
 * PF_DL_DISCARD deletes any .part/.meta first. With neither flag an
 * existing .part is an error.
 *
 * Runs without the page-fetch lock on its own connection, so it can run on
 * a background thread while http_fetch* and http_post run on another.
 * progress (may be NULL) is called on the calling thread at most ~10 times
 * a second, plus at the start and the end of the body; got counts from the
 * resume point, total is the full size. body is "". */
#define PF_DL_RESUME  1u
#define PF_DL_DISCARD 2u
HttpResponse *http_download(const char *url, const char *path, int max_redirects,
                            volatile const int *cancel, unsigned dl_flags,
                            PfProgressFn progress, void *ctx);

/* 1 if "<path>.part" has bytes and a readable "<path>.part.meta": *have
 * gets the .part size and *total the saved full size (-1 unknown); either
 * pointer may be NULL. Else 0. */
int pf_download_partial(const char *path, unsigned long long *have, long long *total);

/* File name to save a download under: Content-Disposition filename*= (RFC
 * 8187, percent-decoded) or filename=, else the URL's last path segment
 * (percent-decoded), else "download". Any directory part is dropped,
 * control characters and ':' become '_', leading dots are removed, and the
 * name is cut to outsz-1 bytes keeping the extension. headers or url may
 * be NULL. Returns 0, or -1 if out is NULL or outsz is 0. */
int pf_download_filename(const char *headers, const char *url, char *out, size_t outsz);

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
