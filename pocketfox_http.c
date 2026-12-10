/*
 * pocketfox_http.c — HTTP client for PocketFox
 *
 * Features:
 *   - HTTP and HTTPS (via pocketfox_ssl_* for TLS)
 *   - Redirect following (301, 302, 303, 307, 308)
 *   - Chunked, Content-Length and close-delimited bodies, with size caps
 *   - gzip/deflate Content-Encoding (system zlib)
 *   - Keep-alive: one idle connection is reused for the next request to
 *     the same server, skipping the TCP and TLS handshakes entirely
 *   - Stop: a cancel flag checked at least once a second
 *   - POST (form submission) and streaming downloads to a file
 *   - gethostbyname DNS (Tiger-compatible, no getaddrinfo)
 * One page fetch runs at a time (g_fetch_lock serializes callers on any
 * thread; it also guards the kept-alive connection). Downloads run beside
 * page fetches on their own connections, without that lock. Shared state
 * and its guard: g_idle (g_fetch_lock), gethostbyname (g_dns_lock), the
 * cookie jar (g_cookie_lock); the cancel flag and PF_FETCH_* flags travel
 * with each request.
 *
 * Build: gcc -std=c99 -O2 -c pocketfox_http.c   (link with -lz)
 */

#include "pocketfox_http.h"
#include "pocketfox_cookies.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>    /* strncasecmp */
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>      /* gethostbyname — Tiger-safe */
#include <arpa/inet.h>
#include <sys/time.h>
#include <time.h>
#include <pthread.h>
#include <zlib.h>

/* SSL functions from pocketfox_ssl_tiger.c */
extern PocketFoxSSL *pocketfox_ssl_new(void);
extern void pocketfox_ssl_free(PocketFoxSSL *ctx);
extern int pocketfox_ssl_connect(PocketFoxSSL *ctx, const char *hostname, int port);
extern int pocketfox_ssl_read(PocketFoxSSL *ctx, unsigned char *buf, size_t len);
extern int pocketfox_ssl_write(PocketFoxSSL *ctx, const unsigned char *buf, size_t len);
extern void pocketfox_ssl_close(PocketFoxSSL *ctx);
extern const char *pocketfox_ssl_error(PocketFoxSSL *ctx);
extern void pocketfox_ssl_set_nonblocking_reads(PocketFoxSSL *ctx, int on);
extern void pocketfox_ssl_set_cancel(PocketFoxSSL *ctx, volatile const int *flag);
extern int pocketfox_ssl_resumed(PocketFoxSSL *ctx);
#define POCKETFOX_SSL_TIMEOUT (-2)   /* as in pocketfox_ssl.h */

/* ============================================
 * URL Parser
 * ============================================ */

int pf_parse_url(const char *url, PfURL *out) {
    memset(out, 0, sizeof(PfURL));
    strcpy(out->path, "/");
    out->port = 443;
    strcpy(out->scheme, "https");

    const char *p = url;

    if (strncmp(p, "https://", 8) == 0) {
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        strcpy(out->scheme, "http");
        out->port = 80;
        p += 7;
    }

    int i = 0;
    while (*p && *p != '/' && *p != ':' && *p != '?' && *p != '#' && i < 255) {
        out->host[i++] = *p++;
    }
    out->host[i] = '\0';

    if (*p == ':') {
        p++;
        out->port = atoi(p);
        while (*p && *p != '/' && *p != '?' && *p != '#') p++;
    }

    if (*p == '/') {
        strncpy(out->path, p, sizeof(out->path) - 1);
    } else if (*p == '?') {
        /* "host?q" — the request target must still start with '/' */
        snprintf(out->path, sizeof(out->path), "/%s", p);
    }
    /* The fragment (#...) is for the browser, never sent to the server. */
    {
        char *hash = strchr(out->path, '#');
        if (hash) *hash = '\0';
        if (out->path[0] == '\0') strcpy(out->path, "/");
    }

    return strlen(out->host) > 0;
}

/* ============================================
 * Header Parsing Helpers
 * ============================================ */

/* Case-insensitive header search. Returns value start (after ": ") */
static const char *find_header(const char *headers, const char *name) {
    size_t nlen = strlen(name);
    const char *p = headers;
    while (*p) {
        if (strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            p += nlen + 1;
            while (*p == ' ') p++;
            return p;
        }
        /* Skip to next line */
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return NULL;
}

/* Extract header value into buffer (up to \r\n or \n) */
static void extract_header_value(const char *start, char *buf, size_t bufsz) {
    size_t i = 0;
    while (start[i] && start[i] != '\r' && start[i] != '\n' && i < bufsz - 1) {
        buf[i] = start[i];
        i++;
    }
    buf[i] = '\0';
}

/* ============================================
 * Connections (HTTP or HTTPS), buffered, with keep-alive
 * ============================================ */

#define PF_MAX_HEADER   (64 * 1024)
#define PF_MAX_BODY     (8 * 1024 * 1024)    /* bytes on the wire */
#define PF_MAX_DECODED  (16 * 1024 * 1024)   /* after decompression */
#define PF_IDLE_LIMIT   30                   /* seconds with no data */
#define PF_KEEPALIVE_S  15                   /* reuse an idle connection this long */

#define IO_TIMEOUT (-2)

typedef struct {
    int           is_ssl;
    PocketFoxSSL *ssl;
    int           fd;            /* plain HTTP */
    char          host[256];
    int           port;
    time_t        idle_since;
    int           served;        /* responses read on this connection */
    volatile const int *cancel;  /* Stop flag of the request using it */
    unsigned char buf[16384];
    size_t        bpos, blen;
} Connection;

static Connection          *g_idle = NULL;     /* the one kept-alive connection */
static pthread_mutex_t      g_fetch_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t      g_dns_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t      g_cookie_lock = PTHREAD_MUTEX_INITIALIZER;

static int stop_requested(volatile const int *cancel) { return cancel && *cancel; }

static int plain_connect(const char *hostname, int port) {
    struct hostent *he;
    struct sockaddr_in addr;
    struct timeval tv;
    int fd, found = 0;
    memset(&addr, 0, sizeof(addr));
    /* Tiger-safe DNS: gethostbyname returns static storage, so copy the
     * address out under g_dns_lock (a download may resolve meanwhile). */
    pthread_mutex_lock(&g_dns_lock);
    he = gethostbyname(hostname);
    if (he && he->h_addrtype == AF_INET && he->h_length == 4) {
        memcpy(&addr.sin_addr, he->h_addr_list[0], 4);
        found = 1;
    }
    pthread_mutex_unlock(&g_dns_lock);
    if (!found) return -1;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    /* Wake up every second while waiting, to notice Stop. */
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#ifdef SO_NOSIGPIPE
    {   /* a write to a closed connection must not kill the browser */
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
#endif
    return fd;
}

static Connection *conn_open(const char *host, int port, int use_ssl, volatile const int *cancel,
                             char *err, size_t errsz) {
    Connection *c = (Connection *)calloc(1, sizeof(Connection));
    if (!c) { snprintf(err, errsz, "Out of memory"); return NULL; }
    c->is_ssl = use_ssl;
    c->fd = -1;
    c->port = port;
    c->cancel = cancel;
    snprintf(c->host, sizeof(c->host), "%s", host);
    if (use_ssl) {
        c->ssl = pocketfox_ssl_new();
        if (!c->ssl) { free(c); snprintf(err, errsz, "Out of memory"); return NULL; }
        pocketfox_ssl_set_nonblocking_reads(c->ssl, 1);
        pocketfox_ssl_set_cancel(c->ssl, cancel);
        if (pocketfox_ssl_connect(c->ssl, host, port) != 0) {
            snprintf(err, errsz, "%s", pocketfox_ssl_error(c->ssl));
            pocketfox_ssl_free(c->ssl);
            free(c);
            return NULL;
        }
    } else {
        c->fd = plain_connect(host, port);
        if (c->fd < 0) {
            snprintf(err, errsz, "Connection failed: %s:%d", host, port);
            free(c);
            return NULL;
        }
    }
    return c;
}

static void conn_close(Connection *c) {
    if (!c) return;
    if (c->is_ssl) {
        pocketfox_ssl_close(c->ssl);   /* also saves the TLS session */
        pocketfox_ssl_free(c->ssl);
    } else if (c->fd >= 0) {
        close(c->fd);
    }
    free(c);
}

static int conn_write_all(Connection *c, const char *buf, size_t len) {
    if (c->is_ssl)
        return pocketfox_ssl_write(c->ssl, (const unsigned char *)buf, len) == (int)len ? 0 : -1;
    while (len > 0) {
        ssize_t n = send(c->fd, buf, len, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        buf += n;
        len -= (size_t)n;
    }
    return 0;
}

/* One read from the network: >0 bytes, 0 end of stream, -1 error,
 * IO_TIMEOUT when a second passed with no data. */
static int conn_read_raw(Connection *c, unsigned char *buf, size_t len) {
    if (c->is_ssl) {
        int n = pocketfox_ssl_read(c->ssl, buf, len);
        if (n == POCKETFOX_SSL_TIMEOUT) return IO_TIMEOUT;
        return n < 0 ? -1 : n;
    } else {
        ssize_t n = recv(c->fd, buf, len, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return IO_TIMEOUT;
        return n < 0 ? -1 : (int)n;
    }
}

/* Refill the buffer. 1 = data, 0 = end of stream, -1 = error/stopped/timed out
 * (err says which). */
static int conn_fill(Connection *c, char *err, size_t errsz) {
    int idle = 0;
    c->bpos = c->blen = 0;
    for (;;) {
        int n;
        if (stop_requested(c->cancel)) { snprintf(err, errsz, "Stopped"); return -1; }
        n = conn_read_raw(c, c->buf, sizeof(c->buf));
        if (n > 0) { c->blen = (size_t)n; return 1; }
        if (n == 0) return 0;
        if (n == IO_TIMEOUT) {
            if (++idle >= PF_IDLE_LIMIT) { snprintf(err, errsz, "The server stopped responding"); return -1; }
            continue;
        }
        snprintf(err, errsz, "Connection error while reading");
        return -1;
    }
}

/* ============================================
 * Growable buffer with a hard cap
 * ============================================ */

/* Download target: body bytes go to a file instead of memory. */
typedef struct {
    int                fd;
    int                werr;      /* errno of a failed write */
    unsigned long long got;
    long long          total;     /* Content-Length, -1 unknown */
    PfProgressFn       progress;
    void              *ctx;
    struct timeval     last;      /* last progress call */
} FileSink;

typedef struct {
    char  *p;
    size_t n, cap, max;
    int    over;          /* hit max: the rest was dropped */
    FileSink *file;       /* non-NULL: write to the file, no cap */
} Buf;

static void sink_progress(FileSink *f, int force) {
    struct timeval now;
    long ms;
    if (!f->progress) return;
    gettimeofday(&now, NULL);
    ms = (long)(now.tv_sec - f->last.tv_sec) * 1000 + (long)(now.tv_usec - f->last.tv_usec) / 1000;
    if (!force && ms >= 0 && ms < 100) return;    /* at most ~10 calls a second */
    f->last = now;
    f->progress(f->ctx, f->got, f->total);
}

static int sink_write(FileSink *f, const char *data, size_t len) {
    while (len > 0) {
        ssize_t n = write(f->fd, data, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { f->werr = n < 0 ? errno : EIO; return -1; }
        data += n;
        len -= (size_t)n;
        f->got += (unsigned long long)n;
    }
    sink_progress(f, 0);
    return 0;
}

static int buf_add(Buf *b, const void *data, size_t len) {
    if (b->file) return sink_write(b->file, (const char *)data, len);
    if (b->over) return 0;
    if (len > b->max - b->n) {     /* keep what fits, then stop */
        len = b->max - b->n;
        b->over = 1;
    }
    if (b->n + len + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 16384;
        char *np;
        while (nc < b->n + len + 1) nc *= 2;
        if (nc > b->max + 1) nc = b->max + 1;
        np = (char *)realloc(b->p, nc);
        if (!np) return -1;
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->n, data, len);
    b->n += len;
    b->p[b->n] = '\0';
    return 0;
}

/* Read one line (without CR/LF) of at most maxlen bytes. 1 ok, 0 end of
 * stream before a full line, -1 error or too long. */
static int read_line(Connection *c, char *line, size_t maxlen, char *err, size_t errsz) {
    size_t n = 0;
    for (;;) {
        if (c->bpos == c->blen) {
            int r = conn_fill(c, err, errsz);
            if (r <= 0) return r;
        }
        while (c->bpos < c->blen) {
            char ch = (char)c->buf[c->bpos++];
            if (ch == '\n') {
                if (n > 0 && line[n - 1] == '\r') n--;
                line[n] = '\0';
                return 1;
            }
            if (n + 1 >= maxlen) { snprintf(err, errsz, "Malformed response (line too long)"); return -1; }
            line[n++] = ch;
        }
    }
}

#define PF_UNTIL_EOF ((unsigned long long)-1)

/* "Out of memory", or why the download file could not be written. */
static void add_error(const Buf *b, char *err, size_t errsz) {
    if (b->file) snprintf(err, errsz, "Could not write the file: %s", strerror(b->file->werr));
    else snprintf(err, errsz, "Out of memory");
}

/* Append exactly len body bytes (len == PF_UNTIL_EOF: until end of stream). */
static int read_body(Connection *c, Buf *b, unsigned long long len, char *err, size_t errsz) {
    int until_eof = (len == PF_UNTIL_EOF);
    while (until_eof || len > 0) {
        size_t avail, take;
        if (c->bpos == c->blen) {
            int r = conn_fill(c, err, errsz);
            if (r < 0) return -1;
            if (r == 0) {
                if (until_eof) return 0;
                snprintf(err, errsz, "Connection closed before the page finished");
                return -1;
            }
        }
        avail = c->blen - c->bpos;
        take = (!until_eof && len < (unsigned long long)avail) ? (size_t)len : avail;
        if (buf_add(b, c->buf + c->bpos, take) != 0) { add_error(b, err, errsz); return -1; }
        c->bpos += take;
        if (!until_eof) len -= take;
        if (b->over) return 0;     /* cap reached; caller marks it truncated */
    }
    return 0;
}

/* Largest chunk accepted when saving to a file (1 TB). */
#define PF_MAX_FILE_CHUNK ((unsigned long long)1 << 40)

/* Chunked transfer coding (RFC 9112 section 7.1). */
static int read_chunked(Connection *c, Buf *b, char *err, size_t errsz) {
    char line[1024];
    unsigned long long max = b->file ? PF_MAX_FILE_CHUNK : PF_MAX_BODY;
    for (;;) {
        unsigned long long size = 0;
        const char *p;
        int digits = 0;
        if (read_line(c, line, sizeof(line), err, errsz) != 1) {
            if (!err[0]) snprintf(err, errsz, "Connection closed inside a chunk header");
            return -1;
        }
        for (p = line; *p; p++) {
            int v;
            if (*p >= '0' && *p <= '9') v = *p - '0';
            else if (*p >= 'a' && *p <= 'f') v = *p - 'a' + 10;
            else if (*p >= 'A' && *p <= 'F') v = *p - 'A' + 10;
            else break;
            if (size > (max >> 4)) { snprintf(err, errsz, "Chunk too large"); return -1; }
            size = size * 16 + (unsigned long long)v;
            digits++;
        }
        if (!digits || (*p && *p != ';' && *p != ' ' && *p != '\t')) {
            snprintf(err, errsz, "Malformed chunk size");
            return -1;
        }
        if (size == 0) {
            /* trailer fields, then an empty line */
            do {
                if (read_line(c, line, sizeof(line), err, errsz) != 1) {
                    if (!err[0]) snprintf(err, errsz, "Connection closed inside the trailer");
                    return -1;
                }
            } while (line[0] != '\0');
            return 0;
        }
        if (read_body(c, b, size, err, errsz) != 0) return -1;
        if (b->over) return 0;
        if (read_line(c, line, sizeof(line), err, errsz) != 1 || line[0] != '\0') {
            if (!err[0]) snprintf(err, errsz, "Malformed chunk ending");
            return -1;
        }
    }
}

/* ============================================
 * Content-Encoding: gzip / deflate (zlib)
 * ============================================ */

/* Inflate src into a new buffer. wbits: 15+32 = zlib or gzip (auto),
 * -15 = raw deflate. Returns 0 ok, 1 output over the cap (truncated),
 * -1 bad data. */
static int inflate_to(const char *src, size_t len, int wbits, Buf *out) {
    z_stream z;
    unsigned char tmp[16384];
    int ret;
    memset(&z, 0, sizeof(z));
    if (inflateInit2(&z, wbits) != Z_OK) return -1;
    z.next_in = (Bytef *)src;
    z.avail_in = (uInt)len;
    do {
        z.next_out = tmp;
        z.avail_out = sizeof(tmp);
        ret = inflate(&z, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END) {
            /* Z_BUF_ERROR with no input left: the stream was cut short.
             * Keep what decoded (a truncated page beats none). */
            if (ret == Z_BUF_ERROR && z.avail_in == 0 && out->n > 0) break;
            inflateEnd(&z);
            return -1;
        }
        if (buf_add(out, tmp, sizeof(tmp) - z.avail_out) != 0) { inflateEnd(&z); return -1; }
        if (out->over) { inflateEnd(&z); return 1; }
    } while (ret != Z_STREAM_END && (z.avail_in > 0 || z.avail_out == 0));
    /* A gzip member followed by more members is rare for web pages; the
     * first member is the page. */
    inflateEnd(&z);
    return 0;
}

static int decode_content(HttpResponse *resp, Buf *body, const char *enc) {
    Buf out;
    int r;
    memset(&out, 0, sizeof(out));
    out.max = PF_MAX_DECODED;
    if (body->n == 0) return 0;
    r = inflate_to(body->p, body->n, 15 + 32, &out);
    if (r < 0 && strncasecmp(enc, "deflate", 7) == 0) {
        /* Some servers send raw deflate for "deflate". */
        free(out.p);
        memset(&out, 0, sizeof(out));
        out.max = PF_MAX_DECODED;
        r = inflate_to(body->p, body->n, -15, &out);
    }
    if (r < 0) {
        free(out.p);
        snprintf(resp->error, sizeof(resp->error),
                 "Could not decompress the page (%s)", enc);
        return -1;
    }
    if (r == 1) resp->truncated = 1;
    free(body->p);
    *body = out;
    return 0;
}

/* Does a comma-separated header value contain token (case-insensitive)? */
static int header_has_token(const char *headers, const char *name, const char *token) {
    const char *v = find_header(headers, name);
    char val[256], *p;
    size_t tl = strlen(token);
    if (!v) return 0;
    extract_header_value(v, val, sizeof(val));
    for (p = val; *p; ) {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;
        if (strncasecmp(p, token, tl) == 0 &&
            (p[tl] == '\0' || p[tl] == ',' || p[tl] == ' ' || p[tl] == ';' || p[tl] == '\t'))
            return 1;
        while (*p && *p != ',') p++;
    }
    return 0;
}

/* ============================================
 * URL resolution (RFC 3986 section 5.2, http/https only)
 * Used for links and for redirect Location headers.
 * ============================================ */

/* RFC 3986 section 5.2.4 remove_dot_segments, written step for step (A-E).
 * Works on a copy as the input buffer; the result replaces path. */
static void remove_dot_segments(char *path) {
    char inbuf[4096], *in = inbuf;
    size_t o = 0;
    snprintf(inbuf, sizeof(inbuf), "%s", path);
    while (*in) {
        if (strncmp(in, "../", 3) == 0)        in += 3;                     /* A */
        else if (strncmp(in, "./", 2) == 0)    in += 2;
        else if (strncmp(in, "/./", 3) == 0)   in += 2;                     /* B: -> "/" */
        else if (strcmp(in, "/.") == 0)        { in += 1; *in = '/'; in[1] = '\0'; }
        else if (strncmp(in, "/../", 4) == 0 || strcmp(in, "/..") == 0) {   /* C */
            if (in[3] == '/') in += 3;
            else { in += 2; *in = '/'; in[1] = '\0'; }
            while (o > 0 && path[--o] != '/') { }                           /* drop last segment */
        }
        else if (strcmp(in, ".") == 0 || strcmp(in, "..") == 0) in += strlen(in);  /* D */
        else {                                                              /* E */
            do { path[o++] = *in++; } while (*in && *in != '/');
        }
    }
    path[o] = '\0';
}

/* Length of a URI scheme at s ("http" for "http:..."), 0 if none. */
static size_t scheme_len(const char *s) {
    size_t n = 0;
    if (!((s[0] >= 'a' && s[0] <= 'z') || (s[0] >= 'A' && s[0] <= 'Z'))) return 0;
    while (s[n] && s[n] != ':') {
        char c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) return 0;
        n++;
    }
    return s[n] == ':' ? n : 0;
}

int pf_resolve_url(const char *base, const char *ref, char *out, size_t outsz) {
    char scheme[16], auth[300], path[2048], query[2048], merged[4096];
    const char *p, *q;
    size_t n;

    while (*ref == ' ' || *ref == '\t' || *ref == '\n' || *ref == '\r') ref++;

    /* Fragment-only (or empty) reference: same document, nothing to fetch. */
    if (*ref == '#' || *ref == '\0') return PF_URL_SAME_DOC;

    n = scheme_len(ref);
    if (n) {
        if (!((n == 4 && strncasecmp(ref, "http", 4) == 0) ||
              (n == 5 && strncasecmp(ref, "https", 5) == 0)))
            return PF_URL_UNSUPPORTED;          /* mailto:, javascript:, ftp:, ... */
        if (snprintf(merged, sizeof(merged), "%s", ref) >= (int)sizeof(merged))
            return PF_URL_UNSUPPORTED;                      /* would truncate */
        goto finish_absolute;
    }

    /* Split the base URL into scheme, authority, path, query. */
    n = scheme_len(base);
    if (!n || n >= sizeof(scheme) || strncmp(base + n, "://", 3) != 0) return PF_URL_UNSUPPORTED;
    memcpy(scheme, base, n);
    scheme[n] = '\0';
    p = base + n + 3;
    q = p + strcspn(p, "/?#");
    n = (size_t)(q - p);
    if (n >= sizeof(auth)) return PF_URL_UNSUPPORTED;
    memcpy(auth, p, n);
    auth[n] = '\0';
    p = q;
    n = strcspn(p, "?#");
    if (n >= sizeof(path)) n = sizeof(path) - 1;
    memcpy(path, p, n);
    path[n] = '\0';
    if (path[0] == '\0') strcpy(path, "/");
    query[0] = '\0';
    if (p[n] == '?') {
        size_t m = strcspn(p + n, "#");
        if (m >= sizeof(query)) m = sizeof(query) - 1;
        memcpy(query, p + n, m);
        query[m] = '\0';
    }

    if (ref[0] == '/' && ref[1] == '/') {
        if (snprintf(merged, sizeof(merged), "%s:%s", scheme, ref) >= (int)sizeof(merged))  /* //host/path */
            return PF_URL_UNSUPPORTED;                      /* would truncate */
        goto finish_absolute;
    }
    if (ref[0] == '?') {
        if (snprintf(merged, sizeof(merged), "%s://%s%s%s", scheme, auth, path, ref) >= (int)sizeof(merged))
            return PF_URL_UNSUPPORTED;                      /* would truncate */
        goto finish_absolute;
    }
    {
        /* Path reference: absolute (/x) or relative to the base's folder. */
        char newpath[4096];
        const char *refq = ref + strcspn(ref, "?#");
        size_t rlen = (size_t)(refq - ref);
        if (ref[0] == '/') {
            snprintf(newpath, sizeof(newpath), "%.*s", (int)rlen, ref);
        } else {
            char *slash = strrchr(path, '/');
            size_t dlen = slash ? (size_t)(slash - path) + 1 : 1;
            snprintf(newpath, sizeof(newpath), "%.*s%.*s",
                     (int)dlen, slash ? path : "/", (int)rlen, ref);
        }
        remove_dot_segments(newpath);
        if (newpath[0] != '/') {
            memmove(newpath + 1, newpath, strlen(newpath) + 1);
            newpath[0] = '/';
        }
        if (snprintf(merged, sizeof(merged), "%s://%s%s%s", scheme, auth, newpath, refq) >= (int)sizeof(merged))
            return PF_URL_UNSUPPORTED;                      /* would truncate */
    }

finish_absolute:
    /* Drop the fragment: it is never sent to the server. */
    {
        char *hash = strchr(merged, '#');
        if (hash) *hash = '\0';
    }
    if (strlen(merged) >= outsz) return PF_URL_UNSUPPORTED;    /* would truncate */
    strcpy(out, merged);
    return PF_URL_OK;
}

/* ============================================
 * URL bar search, redirect unwrapping, lite sites
 * ============================================ */

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Value of query parameter name in url, percent-decoded ('+' -> ' '). */
static int query_param(const char *url, const char *name, char *out, size_t outsz) {
    const char *q = strchr(url, '?');
    size_t nl = strlen(name);
    while (q) {
        q++;
        if (strncmp(q, name, nl) == 0 && q[nl] == '=') {
            const char *v = q + nl + 1;
            size_t o = 0;
            while (*v && *v != '&' && *v != '#') {
                char c = *v++;
                if (c == '%' && hexval(v[0]) >= 0 && hexval(v[1]) >= 0) {
                    c = (char)(hexval(v[0]) * 16 + hexval(v[1]));
                    v += 2;
                } else if (c == '+') {
                    c = ' ';
                }
                if (o + 1 >= outsz) return 0;
                out[o++] = c;
            }
            out[o] = '\0';
            return 1;
        }
        q = strchr(q, '&');
    }
    return 0;
}

static int host_is(const char *host, const char *domain) {   /* domain or a subdomain */
    size_t hl = strlen(host), dl = strlen(domain);
    return strcasecmp(host, domain) == 0 ||
           (hl > dl && host[hl - dl - 1] == '.' && strcasecmp(host + hl - dl, domain) == 0);
}

int pf_unwrap_redirect(const char *url, char *out, size_t outsz) {
    PfURL u;
    char target[2048];
    if (!pf_parse_url(url, &u)) return 0;
    if ((host_is(u.host, "duckduckgo.com") && strncmp(u.path, "/l/", 3) == 0 &&
         query_param(u.path, "uddg", target, sizeof(target))) ||
        ((host_is(u.host, "google.com") || strncmp(u.host, "www.google.", 11) == 0) &&
         strncmp(u.path, "/url?", 5) == 0 &&
         (query_param(u.path, "q", target, sizeof(target)) ||
          query_param(u.path, "url", target, sizeof(target))))) {
        if ((strncmp(target, "https://", 8) == 0 || strncmp(target, "http://", 7) == 0) &&
            strlen(target) < outsz && !strpbrk(target, " \r\n")) {
            strcpy(out, target);
            return 1;
        }
    }
    return 0;
}

int pf_lite_rewrite(const char *url, char *out, size_t outsz) {
    PfURL u;
    int n = -1;
    if (!pf_parse_url(url, &u) || strcmp(u.scheme, "https") != 0 || u.port != 443) return 0;
    if (!strcasecmp(u.host, "cnn.com") || !strcasecmp(u.host, "www.cnn.com") ||
        !strcasecmp(u.host, "edition.cnn.com")) {
        /* Same paths: front page and articles (about 10x smaller) */
        if (strncmp(u.path, "/videos/", 8) != 0 && strncmp(u.path, "/live-news/", 11) != 0)
            n = snprintf(out, outsz, "https://lite.cnn.com%s", u.path);
    } else if (!strcasecmp(u.host, "npr.org") || !strcasecmp(u.host, "www.npr.org")) {
        /* text.npr.org knows stories by their ID: /nx-s1-123, /g-s1-123 */
        const char *id = strstr(u.path, "/nx-s1-");
        if (!id) id = strstr(u.path, "/g-s1-");
        if (id) {
            size_t len = strcspn(id + 1, "/?#");
            n = snprintf(out, outsz, "https://text.npr.org/%.*s", (int)len, id + 1);
        } else if (!strcmp(u.path, "/")) {
            n = snprintf(out, outsz, "https://text.npr.org/");
        }
    }
    return n > 0 && (size_t)n < outsz;
}

int pf_url_bar(const char *typed, char *out, size_t outsz) {
    const char *t = typed;
    size_t len;
    int search;
    while (*t == ' ' || *t == '\t') t++;
    len = strlen(t);
    while (len && (t[len - 1] == ' ' || t[len - 1] == '\t')) len--;
    if (!len) return -1;
    if (strncasecmp(t, "http://", 7) == 0 || strncasecmp(t, "https://", 8) == 0) {
        search = memchr(t, ' ', len) != NULL;
        if (!search) {
            if (len >= outsz) return -1;
            memcpy(out, t, len);
            out[len] = '\0';
            return 0;
        }
    } else {
        /* A URL has a dot (or is localhost) and no spaces; anything else
         * is a search. */
        size_t k;
        int dot = 0, space = 0;
        for (k = 0; k < len; k++) {
            if (t[k] == '.') dot = 1;
            if (t[k] == ' ') space = 1;
        }
        search = space || !(dot || (len >= 9 && strncasecmp(t, "localhost", 9) == 0));
        if (!search) {
            if (len + 8 >= outsz) return -1;
            memcpy(out, "https://", 8);
            memcpy(out + 8, t, len);
            out[len + 8] = '\0';
            return 0;
        }
    }
    {   /* DuckDuckGo's no-JavaScript results page */
        static const char HEX[] = "0123456789ABCDEF";
        size_t o = (size_t)snprintf(out, outsz, "https://html.duckduckgo.com/html/?q="), k;
        for (k = 0; k < len; k++) {
            unsigned char c = (unsigned char)t[k];
            if (o + 4 >= outsz) return -1;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '.' || c == '_')
                out[o++] = (char)c;
            else if (c == ' ')
                out[o++] = '+';
            else {
                out[o++] = '%';
                out[o++] = HEX[c >> 4];
                out[o++] = HEX[c & 15];
            }
        }
        out[o] = '\0';
        return 1;
    }
}

/* ============================================
 * Page or download: content types and file names
 * ============================================ */

int pf_is_displayable(const char *ct) {
    static const char *const types[] = {
        "application/xhtml+xml", "application/xml", "application/json"
    };
    size_t n, k;
    if (!ct) return 1;
    while (*ct == ' ' || *ct == '\t') ct++;
    n = strcspn(ct, "; \t\r\n");
    if (n == 0) return 1;              /* no type: usually HTML */
    if (n >= 5 && strncasecmp(ct, "text/", 5) == 0) return 1;
    for (k = 0; k < sizeof(types) / sizeof(types[0]); k++)
        if (strlen(types[k]) == n && strncasecmp(ct, types[k], n) == 0) return 1;
    return 0;
}

/* Percent-decode n bytes of src into out (%00 becomes '_'). */
static void pct_decode(const char *src, size_t n, char *out, size_t outsz) {
    size_t i = 0, o = 0;
    while (i < n && o + 1 < outsz) {
        char c = src[i++];
        if (c == '%' && i + 1 < n && hexval(src[i]) >= 0 && hexval(src[i + 1]) >= 0) {
            c = (char)(hexval(src[i]) * 16 + hexval(src[i + 1]));
            if (c == '\0') c = '_';
            i += 2;
        }
        out[o++] = c;
    }
    out[o] = '\0';
}

static void latin1_to_utf8(const char *in, char *out, size_t outsz) {
    size_t o = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        if (c < 0x80) {
            if (o + 1 >= outsz) break;
            out[o++] = (char)c;
        } else {
            if (o + 2 >= outsz) break;
            out[o++] = (char)(0xC0 | (c >> 6));
            out[o++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[o] = '\0';
}

/* Value of parameter name in a Content-Disposition value (quoted-string
 * or token). 1 found, 0 not. */
static int disposition_param(const char *v, const char *name, char *out, size_t outsz) {
    size_t nl = strlen(name);
    const char *p = v + strcspn(v, ";");      /* skip the disposition type */
    while (*p == ';') {
        const char *k;
        size_t kl, o = 0;
        int match;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        k = p;
        while (*p && *p != '=' && *p != ';') p++;
        kl = (size_t)(p - k);
        while (kl && (k[kl - 1] == ' ' || k[kl - 1] == '\t')) kl--;
        if (*p != '=') continue;
        match = kl == nl && strncasecmp(k, name, nl) == 0;
        p++;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '"') {
            p++;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p++;
                if (match && o + 1 < outsz) out[o++] = *p;
                p++;
            }
            if (*p == '"') p++;
            while (*p && *p != ';') p++;
        } else {
            while (*p && *p != ';') {
                if (match && o + 1 < outsz) out[o++] = *p;
                p++;
            }
            while (o && (out[o - 1] == ' ' || out[o - 1] == '\t')) o--;
        }
        if (match) { out[o] = '\0'; return 1; }
    }
    return 0;
}

int pf_download_filename(const char *headers, const char *url, char *out, size_t outsz) {
    char val[2048], raw[1024], name[1024];
    const char *v, *base;
    size_t i, o;
    int got = 0;

    if (!out || outsz == 0) return -1;
    raw[0] = '\0';
    v = headers ? find_header(headers, "Content-Disposition") : NULL;
    if (v) {
        extract_header_value(v, val, sizeof(val));
        /* filename*=charset'lang'percent-encoded (RFC 8187) wins */
        if (disposition_param(val, "filename*", raw, sizeof(raw))) {
            char *q1 = strchr(raw, '\''), *q2 = q1 ? strchr(q1 + 1, '\'') : NULL;
            if (q2) {
                int latin1 = (q1 - raw == 10 && strncasecmp(raw, "iso-8859-1", 10) == 0);
                pct_decode(q2 + 1, strlen(q2 + 1), name, sizeof(name));
                if (latin1) latin1_to_utf8(name, raw, sizeof(raw));
                else snprintf(raw, sizeof(raw), "%s", name);
                got = raw[0] != '\0';
            }
        }
        if (!got && disposition_param(val, "filename", raw, sizeof(raw))) got = raw[0] != '\0';
    }
    if (!got && url) {
        /* last path segment, without query or fragment */
        const char *p = url, *end, *seg;
        size_t sl = scheme_len(url);
        if (sl && strncmp(url + sl, "://", 3) == 0) {
            p = url + sl + 3;
            p += strcspn(p, "/?#");
        }
        end = p + strcspn(p, "?#");
        seg = end;
        while (seg > p && seg[-1] != '/') seg--;
        pct_decode(seg, (size_t)(end - seg), raw, sizeof(raw));
        got = raw[0] != '\0';
    }
    if (!got) strcpy(raw, "download");

    /* Sanitize: no directories, control characters, ':' or leading dots. */
    base = raw;
    for (i = 0; raw[i]; i++)
        if (raw[i] == '/' || raw[i] == '\\') base = raw + i + 1;
    while (*base == '.' || *base == ' ') base++;
    o = 0;
    for (i = 0; base[i] && o + 1 < sizeof(name); i++) {
        unsigned char c = (unsigned char)base[i];
        name[o++] = (c < 0x20 || c == 0x7f || c == ':') ? '_' : (char)c;
    }
    while (o && name[o - 1] == ' ') o--;
    name[o] = '\0';
    if (o == 0) { strcpy(name, "download"); o = 8; }

    if (o < outsz) {
        memcpy(out, name, o + 1);
    } else {
        /* Too long: cut the stem, keep a short extension, and don't split
         * a UTF-8 character. */
        size_t max = outsz - 1, el = 0, keep;
        const char *dot = strrchr(name, '.');
        if (dot && dot != name) el = strlen(dot);
        if (el > 16 || el >= max) el = 0;
        keep = max - el;                /* >= 1: never just ".ext" */
        while (keep > 1 && ((unsigned char)name[keep] & 0xC0) == 0x80) keep--;
        memcpy(out, name, keep);
        memcpy(out + keep, name + o - el, el);
        out[keep + el] = '\0';
    }
    return 0;
}

/* ============================================
 * Main HTTP Fetch
 * ============================================ */

/* Every Set-Cookie line (find_header only finds the first). */
static void store_cookies(const char *headers, const PfURL *u, const char *cpath, unsigned flags) {
    const char *p = headers;
    time_t now = time(NULL);
    if (flags & PF_FETCH_NO_COOKIES) return;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > 11 && strncasecmp(p, "Set-Cookie:", 11) == 0) {
            char *v = (char *)malloc(len - 10);
            if (v) {
                const char *s = p + 11;
                while (*s == ' ' || *s == '\t') s++;
                memcpy(v, s, len - (size_t)(s - p));
                v[len - (size_t)(s - p)] = '\0';
                pthread_mutex_lock(&g_cookie_lock);
                pf_cookies_set(u->host, cpath, strcmp(u->scheme, "https") == 0, v, now);
                pthread_mutex_unlock(&g_cookie_lock);
                free(v);
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

/* Download state, shared by http_download and exchange. */
#define DL_GO        0
#define DL_RESTART   1     /* discard the .part and start over */
#define DL_COMPLETE  2     /* 416: the .part already holds the whole file */
typedef struct {
    int                fd;          /* "<path>.part", opened O_APPEND */
    const char        *meta;        /* "<path>.part.meta" */
    const char        *url;         /* URL of the current request */
    unsigned long long from;        /* bytes already in .part: Range start */
    char               etag[256];   /* validators from .meta */
    char               lastmod[128];
    long long          saved_total; /* from .meta, -1 unknown */
    PfProgressFn       progress;
    void              *ctx;
    int                action;      /* DL_* */
    int                resumed, restarted, disk_error;
    long long          total;
    unsigned long long got;         /* bytes in .part */
} Dl;

/* One request: a GET, or a POST with a body; for downloads (dl) a 2xx
 * body is written to the .part file instead of memory. */
typedef struct {
    const char  *method;      /* "GET" or "POST" */
    const char  *ctype;       /* POST: Content-Type */
    const char  *body;        /* POST: body */
    size_t       body_len;
    volatile const int *cancel;
    unsigned     flags;       /* PF_FETCH_* */
    Dl          *dl;          /* download, or NULL */
} Req;

static int is_redirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

/* Content-Disposition: attachment (the server wants it saved, not shown). */
static int is_attachment(const char *headers) {
    const char *v = find_header(headers, "Content-Disposition");
    return v && strncasecmp(v, "attachment", 10) == 0 &&
           (v[10] == '\0' || v[10] == ';' || v[10] == ' ' || v[10] == '\t' ||
            v[10] == '\r' || v[10] == '\n');
}

/* Content-Range: "bytes a-b/T", "bytes a-b/ *" or "bytes * /T" (no spaces
 * around '/'). *start is (unsigned long long)-1 for "*", *total -1 if unknown.
 * Returns 1 if parsed. */
static int parse_content_range(const char *headers, unsigned long long *start, long long *total) {
    const char *v = find_header(headers, "Content-Range");
    char val[128], *p, *end;
    if (!v) return 0;
    extract_header_value(v, val, sizeof(val));
    if (strncasecmp(val, "bytes", 5) != 0) return 0;
    p = val + 5;
    while (*p == ' ' || *p == '=') p++;
    if (*p == '*') {
        *start = (unsigned long long)-1;
        p++;
    } else {
        *start = strtoull(p, &end, 10);
        if (end == p || *end != '-') return 0;
        p = end + 1;
        strtoull(p, &end, 10);
        if (end == p) return 0;
        p = end;
    }
    if (*p != '/') return 0;
    p++;
    if (*p == '*') { *total = -1; return 1; }
    *total = (long long)strtoull(p, &end, 10);
    return end != p;
}

/* Write .meta (URL, ETag, Last-Modified, total) via a temp file + rename. */
static int write_meta(const Dl *dl) {
    char tmp[4200];
    FILE *f;
    int ok, fd;
    snprintf(tmp, sizeof(tmp), "%s.tmp", dl->meta);
    fd = open(tmp, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd < 0) return -1;
    f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return -1; }
    fprintf(f, "%s\n%s\n%s\n%lld\n", dl->url ? dl->url : "", dl->etag, dl->lastmod, dl->total);
    ok = !ferror(f);
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, dl->meta) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* Header value without CR/LF, "" if absent. */
static void header_copy(const char *headers, const char *name, char *out, size_t outsz) {
    const char *v = find_header(headers, name);
    out[0] = '\0';
    if (v) extract_header_value(v, out, outsz);
}

/* Decide what to do with a download's final response, once its headers
 * are in. DL_GO with *write 1: stream the body into .part; *write 0: read
 * the body into memory (an error status). Otherwise stop (dl->action). */
static int dl_decide(Dl *dl, int status, const char *headers, int has_len,
                     unsigned long long clen, int *write, char *err, size_t errsz) {
    unsigned long long start;
    long long total;
    *write = 0;
    if (status == 206) {
        if (!parse_content_range(headers, &start, &total) || start != dl->from) {
            dl->action = DL_RESTART;          /* never splice mismatched bytes */
            return 0;
        }
        if (dl->from > 0) {
            if (total >= 0 && dl->saved_total >= 0 && total != dl->saved_total) {
                dl->action = DL_RESTART;
                return 0;
            }
            /* No validator was sent: only the total can vouch for the file. */
            if (!dl->etag[0] && !dl->lastmod[0] && (dl->saved_total < 0 || total != dl->saved_total)) {
                dl->action = DL_RESTART;
                return 0;
            }
            dl->resumed = 1;
        }
        dl->total = total >= 0 ? total : dl->saved_total;
        dl->got = dl->from;
        if (dl->from == 0) {
            header_copy(headers, "ETag", dl->etag, sizeof(dl->etag));
            header_copy(headers, "Last-Modified", dl->lastmod, sizeof(dl->lastmod));
            if (write_meta(dl) != 0) goto meta_fail;
        }
        *write = 1;
        return 0;
    }
    if (status == 416) {
        if (dl->from > 0 && dl->saved_total >= 0 && (unsigned long long)dl->saved_total == dl->from &&
            (!parse_content_range(headers, &start, &total) || total < 0 || total == dl->saved_total)) {
            dl->action = DL_COMPLETE;
            dl->total = dl->saved_total;
            dl->got = dl->from;
        } else {
            dl->action = DL_RESTART;
        }
        return 0;
    }
    if (status >= 200 && status < 300) {
        if (dl->from > 0) {          /* Range ignored, or the file changed */
            if (ftruncate(dl->fd, 0) != 0) {
                dl->disk_error = 1;
                snprintf(err, errsz, "Could not write the file: %s", strerror(errno));
                return -1;
            }
            dl->from = 0;
            dl->restarted = 1;
        }
        dl->total = has_len ? (long long)clen : -1;
        dl->got = 0;
        header_copy(headers, "ETag", dl->etag, sizeof(dl->etag));
        header_copy(headers, "Last-Modified", dl->lastmod, sizeof(dl->lastmod));
        if (write_meta(dl) != 0) goto meta_fail;
        *write = 1;
    }
    return 0;

meta_fail:
    dl->disk_error = 1;
    snprintf(err, errsz, "Could not write %s: %s", dl->meta, strerror(errno));
    return -1;
}

/* Send the request and read the response on c. Returns 0 if a response was
 * read (resp filled, *reusable says whether c can serve another request),
 * 1 if c turned out to be dead before any response byte (a kept-alive
 * connection the server had closed: retry on a new one; GET only), -1 on
 * error. */
static int exchange(Connection *c, const PfURL *u, const Req *rq, HttpResponse *resp, int *reusable) {
    char request[12288], hostport[300], line[8192], cookies[8192], cpath[2048], extra[1024];
    Buf head, body;
    FileSink sink;
    Dl *dl = rq->dl;
    int status = 0, chunked, has_len, minor = 1, got_any = 0, final, to_file = 0;
    int get = strcmp(rq->method, "GET") == 0;
    int may_retry = get && c->served > 0;   /* never resend a POST */
    unsigned long long clen = 0;
    const char *v;
    char *msg;
    size_t hlen;
    int werr;

    *reusable = 0;
    memset(&sink, 0, sizeof(sink));
    if ((strcmp(u->scheme, "https") == 0 && u->port == 443) ||
        (strcmp(u->scheme, "http") == 0 && u->port == 80))
        snprintf(hostport, sizeof(hostport), "%s", u->host);
    else
        snprintf(hostport, sizeof(hostport), "%s:%d", u->host, u->port);
    /* Cookies match on the path without the query. */
    snprintf(cpath, sizeof(cpath), "%s", u->path);
    cpath[strcspn(cpath, "?")] = '\0';
    cookies[0] = '\0';
    if (!(rq->flags & PF_FETCH_NO_COOKIES)) {
        pthread_mutex_lock(&g_cookie_lock);
        pf_cookies_header(u->host, cpath, strcmp(u->scheme, "https") == 0, time(NULL),
                          cookies, sizeof(cookies));
        pthread_mutex_unlock(&g_cookie_lock);
    }
    extra[0] = '\0';
    if (!get) {
        const char *ct = (rq->ctype && rq->ctype[0]) ? rq->ctype : "application/x-www-form-urlencoded";
        if (strpbrk(ct, "\r\n") ||
            snprintf(extra, sizeof(extra), "Content-Type: %s\r\nContent-Length: %lu\r\n",
                     ct, (unsigned long)rq->body_len) >= (int)sizeof(extra)) {
            snprintf(resp->error, sizeof(resp->error), "Bad Content-Type for the form");
            return -1;
        }
    } else if (dl && dl->from > 0) {
        /* Resume. If-Range: a strong ETag, else Last-Modified; the server
         * sends the whole file (200) if it changed. */
        const char *ir = (dl->etag[0] && strncmp(dl->etag, "W/", 2) != 0) ? dl->etag
                         : dl->lastmod[0] ? dl->lastmod : NULL;
        snprintf(extra, sizeof(extra), "Range: bytes=%llu-\r\n%s%s%s", dl->from,
                 ir ? "If-Range: " : "", ir ? ir : "", ir ? "\r\n" : "");
    }
    /* gzip/deflate: pages arrive 3-10x smaller, so there is that much less
     * to receive and decrypt; zlib inflates far faster than a G4 decrypts.
     * Images: ask for formats Mac OS X 10.4/10.5 can decode, so servers
     * that would send WebP or AVIF send JPEG/PNG/GIF instead.
     * Downloads: identity, so the file is saved as the server has it. */
    if (snprintf(request, sizeof(request),
                 "%s %s HTTP/1.1\r\n"
                 "Host: %s\r\n"
                 "User-Agent: PocketFox/3.0 (Macintosh; PPC Mac OS X)\r\n"
                 "Accept: %s\r\n"
                 "Accept-Encoding: %s\r\n"
                 "Accept-Language: en\r\n"
                 "%s%s%s"
                 "%s"
                 "Connection: keep-alive\r\n\r\n",
                 rq->method, u->path, hostport,
                 dl ? "*/*"
                 : (rq->flags & PF_FETCH_IMAGE) ? "image/jpeg, image/png, image/gif;q=0.9"
                     : "text/html, application/xhtml+xml, text/plain;q=0.9, */*;q=0.5",
                 dl ? "identity" : "gzip, deflate",
                 cookies[0] ? "Cookie: " : "", cookies, cookies[0] ? "\r\n" : "",
                 extra)
            >= (int)sizeof(request)) {
        snprintf(resp->error, sizeof(resp->error), "URL too long");
        return -1;
    }
    /* Head and body in one write: two small writes would wait on Nagle. */
    hlen = strlen(request);
    msg = request;
    if (!get && rq->body_len > 0) {
        msg = (char *)malloc(hlen + rq->body_len);
        if (!msg) { snprintf(resp->error, sizeof(resp->error), "Out of memory"); return -1; }
        memcpy(msg, request, hlen);
        memcpy(msg + hlen, rq->body, rq->body_len);
        hlen += rq->body_len;
    }
    werr = conn_write_all(c, msg, hlen);
    if (msg != request) free(msg);
    if (werr != 0) {
        if (may_retry) return 1;
        snprintf(resp->error, sizeof(resp->error), "Could not send the request");
        return -1;
    }

    /* Status line and headers; skip 1xx interim responses. */
    memset(&head, 0, sizeof(head));
    head.max = PF_MAX_HEADER;
    for (;;) {
        int r = read_line(c, line, sizeof(line), resp->error, sizeof(resp->error));
        if (r != 1) {
            free(head.p);
            if (!got_any && may_retry && !stop_requested(rq->cancel)) { resp->error[0] = '\0'; return 1; }
            if (!resp->error[0]) snprintf(resp->error, sizeof(resp->error),
                                          got_any ? "Connection closed inside the headers"
                                                  : "Empty response from server");
            return -1;
        }
        got_any = 1;
        if (head.n == 0) {
            if (strlen(line) < 12 || strncmp(line, "HTTP/1.", 7) != 0 || line[8] != ' ') {
                snprintf(resp->error, sizeof(resp->error), "Not an HTTP response");
                return -1;
            }
            minor = line[7] - '0';
            status = atoi(line + 9);
        }
        if (line[0] == '\0') {
            if (status >= 100 && status < 200) {   /* 100 Continue etc. */
                head.n = 0;
                continue;
            }
            break;
        }
        if (buf_add(&head, line, strlen(line)) != 0 || buf_add(&head, "\n", 1) != 0 || head.over) {
            free(head.p);
            snprintf(resp->error, sizeof(resp->error), "Response headers too large");
            return -1;
        }
    }
    resp->headers = head.p ? head.p : (char *)calloc(1, 1);
    resp->status_code = status;
    if (!resp->headers) { snprintf(resp->error, sizeof(resp->error), "Out of memory"); return -1; }
    store_cookies(resp->headers, u, cpath, rq->flags);
    v = find_header(resp->headers, "Content-Type");
    if (v) extract_header_value(v, resp->content_type, sizeof(resp->content_type));
    final = !is_redirect(status) || !find_header(resp->headers, "Location");

    /* Not a page: leave the body unread; the connection goes with it
     * (*reusable stays 0). */
    if ((rq->flags & PF_FETCH_PAGE) && final && status != 204 && status != 304 &&
        (!pf_is_displayable(resp->content_type) || is_attachment(resp->headers))) {
        resp->not_page = 1;
        resp->body = (char *)calloc(1, 1);
        if (!resp->body) { snprintf(resp->error, sizeof(resp->error), "Out of memory"); return -1; }
        return 0;
    }

    /* Body framing (RFC 9112 section 6.3) */
    memset(&body, 0, sizeof(body));
    body.max = PF_MAX_BODY;
    chunked = header_has_token(resp->headers, "Transfer-Encoding", "chunked");
    v = find_header(resp->headers, "Content-Length");
    has_len = 0;
    if (v && !chunked) {
        char num[32], *end;
        unsigned long long n;
        extract_header_value(v, num, sizeof(num));
        n = strtoull(num, &end, 10);
        if (end != num) { has_len = 1; clen = n; }
    }
    if (dl && final) {
        if (dl_decide(dl, status, resp->headers, has_len, clen, &to_file,
                      resp->error, sizeof(resp->error)) != 0)
            return -1;
        if (dl->action != DL_GO) {          /* body unread; connection closed */
            resp->body = (char *)calloc(1, 1);
            if (!resp->body) { snprintf(resp->error, sizeof(resp->error), "Out of memory"); return -1; }
            return 0;
        }
        if (to_file) {
            sink.fd = dl->fd;
            sink.got = dl->got;
            sink.total = dl->total;
            sink.progress = dl->progress;
            sink.ctx = dl->ctx;
            body.file = &sink;
            sink_progress(&sink, 1);
        }
    }
    if (status == 204 || status == 304) {
        /* no body */
    } else if (chunked) {
        if (read_chunked(c, &body, resp->error, sizeof(resp->error)) != 0) goto fail;
    } else if (has_len) {
        if (read_body(c, &body, clen, resp->error, sizeof(resp->error)) != 0) goto fail;
    } else {
        if (read_body(c, &body, PF_UNTIL_EOF, resp->error, sizeof(resp->error)) != 0) goto fail;
        has_len = -1;    /* close-delimited: the connection is used up */
    }
    resp->wire_len = body.n;
    if (body.over) resp->truncated = 1;
    c->served++;
    *reusable = !body.over && has_len != -1 && minor >= 1 &&
                !header_has_token(resp->headers, "Connection", "close");

    if (to_file) {
        /* Saved as sent: no Content-Encoding decoding. */
        dl->got = sink.got;
        sink_progress(&sink, 1);
    } else {
        v = find_header(resp->headers, "Content-Encoding");
        if (v) {
            char enc[64];
            extract_header_value(v, enc, sizeof(enc));
            if (strncasecmp(enc, "gzip", 4) == 0 || strncasecmp(enc, "x-gzip", 6) == 0 ||
                strncasecmp(enc, "deflate", 7) == 0) {
                if (decode_content(resp, &body, enc) != 0) {   /* error set; empty body */
                    free(body.p);
                    memset(&body, 0, sizeof(body));
                }
            } else if (strcasecmp(enc, "identity") != 0) {
                snprintf(resp->error, sizeof(resp->error), "Unsupported Content-Encoding: %s", enc);
                free(body.p);
                memset(&body, 0, sizeof(body));
            }
        }
    }
    if (!body.p) body.p = (char *)calloc(1, 1);
    if (!body.p) { snprintf(resp->error, sizeof(resp->error), "Out of memory"); return -1; }
    resp->body = body.p;
    resp->body_len = body.n;
    return 0;

fail:
    if (to_file) {
        dl->got = sink.got;
        if (sink.werr) dl->disk_error = 1;
    }
    free(body.p);
    return -1;
}

/* One request to url. Page fetches (caller holds g_fetch_lock) may use and
 * refill the kept-alive connection; downloads never touch it. */
static HttpResponse *http_fetch_single(const char *url, const Req *rq) {
    HttpResponse *resp = (HttpResponse *)calloc(1, sizeof(HttpResponse));
    PfURL parsed;
    int use_ssl, attempt;
    int get = strcmp(rq->method, "GET") == 0;
    if (!resp) return NULL;
    strncpy(resp->final_url, url, sizeof(resp->final_url) - 1);

    if (!pf_parse_url(url, &parsed)) {
        snprintf(resp->error, sizeof(resp->error), "Invalid URL: %s", url);
        resp->status_code = -1;
        return resp;
    }
    if (rq->dl) rq->dl->url = url;
    use_ssl = (strcmp(parsed.scheme, "https") == 0);
    fprintf(stderr, "[PocketFox] %s%s %s:%d%s\n", rq->dl ? "Download " : get ? "" : "POST ",
            use_ssl ? "HTTPS" : "HTTP", parsed.host, parsed.port, parsed.path);

    for (attempt = 0; attempt < 2; attempt++) {
        Connection *c = NULL;
        int reusable = 0, r;

        /* Reuse the kept-alive connection if it is to this server and fresh.
         * A POST always takes a new connection: the server may already have
         * closed an idle one, and a POST that may have arrived is not sent
         * again. */
        if (!rq->dl && g_idle) {     /* downloads never touch g_idle */
            if (get && g_idle->is_ssl == use_ssl && g_idle->port == parsed.port &&
                strcasecmp(g_idle->host, parsed.host) == 0 &&
                time(NULL) - g_idle->idle_since < PF_KEEPALIVE_S && attempt == 0) {
                c = g_idle;
                resp->reused = 1;
            } else {
                conn_close(g_idle);
            }
            g_idle = NULL;
        }
        if (!c) {
            resp->reused = 0;
            c = conn_open(parsed.host, parsed.port, use_ssl, rq->cancel, resp->error, sizeof(resp->error));
            if (!c) {
                if (stop_requested(rq->cancel)) snprintf(resp->error, sizeof(resp->error), "Stopped");
                resp->status_code = -1;
                return resp;
            }
        }
        c->cancel = rq->cancel;
        if (c->is_ssl) {
            pocketfox_ssl_set_cancel(c->ssl, rq->cancel);
            if (!resp->reused) resp->tls_resumed = pocketfox_ssl_resumed(c->ssl);
        }

        r = exchange(c, &parsed, rq, resp, &reusable);
        if (r == 1) {              /* stale kept-alive connection: once more, fresh */
            conn_close(c);
            free(resp->headers);
            resp->headers = NULL;
            continue;
        }
        if (r == 0 && reusable && !rq->dl) {
            if (c->is_ssl) pocketfox_ssl_set_cancel(c->ssl, NULL);
            c->cancel = NULL;
            c->idle_since = time(NULL);
            c->bpos = c->blen = 0;
            g_idle = c;
        } else {
            conn_close(c);
        }
        if (r < 0) {
            resp->status_code = -1;
            if (stop_requested(rq->cancel)) snprintf(resp->error, sizeof(resp->error), "Stopped");
        }
        return resp;
    }
    snprintf(resp->error, sizeof(resp->error), "The server closed the connection");
    resp->status_code = -1;
    return resp;
}

/* ============================================
 * Public API: Fetch with redirect following
 * ============================================ */

static HttpResponse *fetch_redirects(const char *url, int max_redirects, const Req *first) {
    char current_url[2048];
    int redirects = 0;
    Req rq = *first;
    snprintf(current_url, sizeof(current_url), "%s", url);

    while (1) {
        HttpResponse *resp = http_fetch_single(current_url, &rq);
        if (!resp) return NULL;

        resp->redirect_count = redirects;

        /* Check for redirect */
        if (is_redirect(resp->status_code) && resp->headers) {
            const char *loc;
            char location[2048], resolved[2048];

            if (redirects >= max_redirects) {
                snprintf(resp->error, sizeof(resp->error),
                         "Too many redirects (%d)", redirects);
                return resp;
            }
            loc = find_header(resp->headers, "Location");
            if (!loc) {
                snprintf(resp->error, sizeof(resp->error),
                         "Redirect %d but no Location header", resp->status_code);
                return resp;
            }
            extract_header_value(loc, location, sizeof(location));
            if (pf_resolve_url(current_url, location, resolved, sizeof(resolved)) != PF_URL_OK) {
                snprintf(resp->error, sizeof(resp->error),
                         "Redirect %d to an unsupported URL: %.200s", resp->status_code, location);
                resp->status_code = -1;
                return resp;
            }
            fprintf(stderr, "[PocketFox] Redirect %d -> %s\n", resp->status_code, resolved);
            /* After a POST, 301/302/303 load the target with a GET, as
             * browsers do; 307/308 repeat the POST. */
            if (resp->status_code != 307 && resp->status_code != 308) {
                rq.method = "GET";
                rq.ctype = NULL;
                rq.body = NULL;
                rq.body_len = 0;
            }
            http_response_free(resp);
            snprintf(current_url, sizeof(current_url), "%s", resolved);
            redirects++;
            continue;
        }

        snprintf(resp->final_url, sizeof(resp->final_url), "%s", current_url);
        if (rq.dl) rq.dl->url = NULL;       /* pointed into current_url */
        return resp;
    }
}

static HttpResponse *fetch_locked(const char *url, int max_redirects, const Req *rq) {
    HttpResponse *resp;
    pthread_mutex_lock(&g_fetch_lock);
    resp = fetch_redirects(url, max_redirects, rq);
    pthread_mutex_unlock(&g_fetch_lock);
    return resp;
}

static void req_get(Req *rq, volatile const int *cancel, unsigned flags) {
    memset(rq, 0, sizeof(*rq));
    rq->method = "GET";
    rq->cancel = cancel;
    rq->flags = flags;
}

HttpResponse *http_fetch_opts(const char *url, int max_redirects,
                              volatile const int *cancel, unsigned flags) {
    Req rq;
    req_get(&rq, cancel, flags);
    return fetch_locked(url, max_redirects, &rq);
}

HttpResponse *http_fetch_cancellable(const char *url, int max_redirects,
                                     volatile const int *cancel) {
    return http_fetch_opts(url, max_redirects, cancel, 0);
}

HttpResponse *http_fetch(const char *url, int max_redirects) {
    return http_fetch_cancellable(url, max_redirects, NULL);
}

HttpResponse *http_post(const char *url, int max_redirects,
                        volatile const int *cancel, unsigned flags,
                        const char *content_type, const char *body, size_t body_len) {
    Req rq;
    req_get(&rq, cancel, flags);
    rq.method = "POST";
    rq.ctype = content_type;
    rq.body = body;
    rq.body_len = body ? body_len : 0;
    return fetch_locked(url, max_redirects, &rq);
}

/* ============================================
 * Downloads (resumable)
 * ============================================ */

/* A response carrying only an error (body "", status -1). */
static HttpResponse *error_response(const char *url, const char *msg) {
    HttpResponse *r = (HttpResponse *)calloc(1, sizeof(HttpResponse));
    if (!r) return NULL;
    snprintf(r->final_url, sizeof(r->final_url), "%s", url ? url : "");
    snprintf(r->error, sizeof(r->error), "%s", msg);
    r->status_code = -1;
    r->download_total = -1;
    r->body = (char *)calloc(1, 1);
    return r;
}

/* Read .meta: URL (skipped), ETag, Last-Modified, total. 1 ok, 0 missing
 * or malformed. */
static int read_meta(const char *meta, char *etag, size_t esz, char *lastmod, size_t lsz,
                     long long *total) {
    char line[4200];
    FILE *f = fopen(meta, "r");
    int i, ok = 1;
    if (!f) return 0;
    for (i = 0; i < 4 && ok; i++) {
        size_t n;
        if (!fgets(line, sizeof(line), f)) { ok = 0; break; }
        n = strlen(line);
        if (n == 0 || line[n - 1] != '\n') { ok = 0; break; }
        line[n - 1] = '\0';
        if (i == 1 && etag) snprintf(etag, esz, "%s", line);
        if (i == 2 && lastmod) snprintf(lastmod, lsz, "%s", line);
        if (i == 3) {
            char *end;
            long long t = strtoll(line, &end, 10);
            if (end == line || *end) ok = 0;
            else if (total) *total = t;
        }
    }
    fclose(f);
    return ok;
}

int pf_download_partial(const char *path, unsigned long long *have, long long *total) {
    char part[4096], meta[4200];
    struct stat st;
    long long t = -1;
    if (!path || snprintf(part, sizeof(part), "%s.part", path) >= (int)sizeof(part)) return 0;
    snprintf(meta, sizeof(meta), "%s.meta", part);
    if (stat(part, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return 0;
    if (!read_meta(meta, NULL, 0, NULL, 0, &t)) return 0;
    if (have) *have = (unsigned long long)st.st_size;
    if (total) *total = t;
    return 1;
}

HttpResponse *http_download(const char *url, const char *path, int max_redirects,
                            volatile const int *cancel, unsigned dl_flags,
                            PfProgressFn progress, void *ctx) {
    HttpResponse *resp = NULL;
    char part[4096], meta[4200], msg[600];
    struct stat st;
    Req rq;
    Dl dl;
    int attempt, restarted = 0;

    if (!url || !path || !path[0]) return error_response(url, "No file to save to");
    if (snprintf(part, sizeof(part), "%s.part", path) >= (int)sizeof(part))
        return error_response(url, "File name too long");
    snprintf(meta, sizeof(meta), "%s.meta", part);
    if (lstat(path, &st) == 0) {
        snprintf(msg, sizeof(msg), "%.500s already exists", path);
        return error_response(url, msg);
    }
    if (dl_flags & PF_DL_DISCARD) {
        unlink(part);
        unlink(meta);
    }

    memset(&dl, 0, sizeof(dl));
    dl.meta = meta;
    dl.saved_total = -1;
    dl.total = -1;
    dl.progress = progress;
    dl.ctx = ctx;
    if ((dl_flags & PF_DL_RESUME) && lstat(part, &st) == 0) {
        if (!S_ISREG(st.st_mode)) {
            snprintf(msg, sizeof(msg), "%.500s is not a file", part);
            return error_response(url, msg);
        }
        dl.fd = open(part, O_WRONLY | O_APPEND);
        if (dl.fd >= 0 && read_meta(meta, dl.etag, sizeof(dl.etag), dl.lastmod, sizeof(dl.lastmod),
                                    &dl.saved_total) && st.st_size > 0) {
            dl.from = (unsigned long long)st.st_size;
        } else if (dl.fd >= 0 && ftruncate(dl.fd, 0) != 0) {   /* nothing to trust: over */
            close(dl.fd);
            dl.fd = -1;
        }
    } else {
        dl.fd = open(part, O_CREAT | O_EXCL | O_WRONLY | O_APPEND, 0644);
        if (dl.fd < 0 && errno == EEXIST) {
            snprintf(msg, sizeof(msg), "%.400s exists (resume or discard it)", part);
            return error_response(url, msg);
        }
    }
    if (dl.fd < 0) {
        snprintf(msg, sizeof(msg), "Could not open %.400s: %s", part, strerror(errno));
        return error_response(url, msg);
    }

    /* No g_fetch_lock: a download has its own connection, so page fetches
     * go on meanwhile. At most one restart (DL_RESTART). */
    req_get(&rq, cancel, 0);
    rq.dl = &dl;
    for (attempt = 0; attempt < 2; attempt++) {
        dl.action = DL_GO;
        resp = fetch_redirects(url, max_redirects, &rq);
        if (!resp || dl.action != DL_RESTART) break;
        if (attempt == 1) {
            snprintf(resp->error, sizeof(resp->error), "The server's ranges do not match the file");
            break;
        }
        http_response_free(resp);
        resp = NULL;
        if (ftruncate(dl.fd, 0) != 0) {
            resp = error_response(url, "Could not write the file");
            dl.disk_error = 1;
            break;
        }
        unlink(meta);
        dl.from = 0;
        dl.saved_total = -1;
        dl.etag[0] = dl.lastmod[0] = '\0';
        restarted = 1;
    }

    if (close(dl.fd) != 0 && resp && !resp->error[0]) {
        snprintf(resp->error, sizeof(resp->error), "Could not write the file: %s", strerror(errno));
        dl.disk_error = 1;
    }
    if (!resp) {
        unlink(part);
        unlink(meta);
        return NULL;
    }
    if (!resp->body) resp->body = (char *)calloc(1, 1);
    resp->download_bytes = dl.got;
    resp->download_total = dl.total;
    resp->resumed = dl.resumed && !dl.restarted;
    resp->restarted = dl.restarted || restarted;
    if (dl.action == DL_COMPLETE && !resp->error[0])
        resp->status_code = 200;     /* the 416 confirmed the .part is the whole file */
    if (!resp->error[0] &&
        (resp->status_code < 200 || resp->status_code > 299))
        snprintf(resp->error, sizeof(resp->error), "The server answered %d", resp->status_code);
    if (!resp->error[0] && dl.total >= 0 && dl.got != (unsigned long long)dl.total)
        snprintf(resp->error, sizeof(resp->error), "The file is incomplete");
    if (!resp->error[0]) {
        /* link() refuses to replace an existing file; rename() is the
         * fallback for volumes without hard links. */
        if (link(part, path) == 0) {
            unlink(part);
            unlink(meta);
        } else if (errno == EEXIST || lstat(path, &st) == 0) {
            snprintf(resp->error, sizeof(resp->error), "%.400s already exists", path);
        } else if (rename(part, path) != 0) {
            snprintf(resp->error, sizeof(resp->error), "Could not save %.400s: %s", path, strerror(errno));
        } else {
            unlink(meta);
        }
        if (!resp->error[0]) return resp;
    }
    /* Failed. Keep a .part with bytes in it (resumable) unless the disk
     * failed; drop an empty one. */
    if (dl.disk_error || stat(part, &st) != 0 || st.st_size == 0) {
        unlink(part);
        unlink(meta);
    }
    return resp;
}

void http_close_idle(void) {
    pthread_mutex_lock(&g_fetch_lock);
    conn_close(g_idle);
    g_idle = NULL;
    pthread_mutex_unlock(&g_fetch_lock);
}

void http_response_free(HttpResponse *resp) {
    if (!resp) return;
    free(resp->headers);
    free(resp->body);
    free(resp);
}
