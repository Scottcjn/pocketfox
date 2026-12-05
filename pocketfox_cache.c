/* SPDX-License-Identifier: MIT
 * pocketfox_cache.c — see pocketfox_cache.h. Link with -lz.
 */
#include "pocketfox_cache.h"
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

typedef struct {
    int            used;
    char           url[2048];        /* final URL */
    char           asked[2048];      /* requested URL ("" if the same) */
    char           content_type[128];
    int            status;
    unsigned char *z;                /* zlib-compressed body */
    size_t         zlen, len;
    unsigned long  stamp;
} Entry;

static Entry         g_e[PF_CACHE_MAX_PAGES];
static unsigned long g_clock = 0;

static void drop(Entry *e) {
    free(e->z);
    memset(e, 0, sizeof(*e));
}

static size_t total_bytes(void) {
    size_t t = 0;
    int k;
    for (k = 0; k < PF_CACHE_MAX_PAGES; k++) if (g_e[k].used) t += g_e[k].zlen;
    return t;
}

static Entry *lru(void) {
    Entry *v = NULL;
    int k;
    for (k = 0; k < PF_CACHE_MAX_PAGES; k++)
        if (g_e[k].used && (!v || g_e[k].stamp < v->stamp)) v = &g_e[k];
    return v;
}

static Entry *find(const char *url) {
    int k;
    for (k = 0; k < PF_CACHE_MAX_PAGES; k++)
        if (g_e[k].used && (strcmp(g_e[k].url, url) == 0 ||
                            (g_e[k].asked[0] && strcmp(g_e[k].asked, url) == 0)))
            return &g_e[k];
    return NULL;
}

int pf_cache_put(const char *requested_url, const HttpResponse *resp) {
    uLongf zlen;
    unsigned char *z;
    Entry *e;
    int k;

    if (!resp || resp->status_code != 200 || !resp->body || resp->truncated) return -1;
    if (strlen(resp->final_url) >= sizeof(e->url)) return -1;
    zlen = compressBound((uLong)resp->body_len);
    if (zlen > PF_CACHE_MAX_BYTES) return -1;        /* too big to be worth keeping */
    z = (unsigned char *)malloc(zlen ? zlen : 1);
    if (!z) return -1;
    /* Level 1: about as small as level 6 for HTML, several times faster to
     * make, and inflating costs the same at any level. */
    if (compress2(z, &zlen, (const Bytef *)resp->body, (uLong)resp->body_len, 1) != Z_OK ||
        zlen > PF_CACHE_MAX_BYTES) {
        free(z);
        return -1;
    }
    {   /* give back the unused part of the compressBound() allocation */
        unsigned char *s = (unsigned char *)realloc(z, zlen ? zlen : 1);
        if (s) z = s;
    }

    e = find(resp->final_url);
    if (e) drop(e);
    while (total_bytes() + zlen > PF_CACHE_MAX_BYTES && (e = lru()) != NULL) drop(e);
    e = NULL;
    for (k = 0; k < PF_CACHE_MAX_PAGES; k++) if (!g_e[k].used) { e = &g_e[k]; break; }
    if (!e) { e = lru(); drop(e); }

    e->used = 1;
    strcpy(e->url, resp->final_url);
    e->asked[0] = '\0';
    if (requested_url && strcmp(requested_url, resp->final_url) != 0 &&
        strlen(requested_url) < sizeof(e->asked))
        strcpy(e->asked, requested_url);
    memcpy(e->content_type, resp->content_type, sizeof(e->content_type));
    e->content_type[sizeof(e->content_type) - 1] = '\0';
    e->status = resp->status_code;
    e->z = z;
    e->zlen = zlen;
    e->len = resp->body_len;
    e->stamp = ++g_clock;
    return 0;
}

HttpResponse *pf_cache_get(const char *url) {
    Entry *e = find(url);
    HttpResponse *r;
    uLongf len;
    if (!e) return NULL;
    r = (HttpResponse *)calloc(1, sizeof(HttpResponse));
    if (!r) return NULL;
    r->body = (char *)malloc(e->len + 1);
    r->headers = (char *)calloc(1, 1);
    len = (uLongf)e->len;
    if (!r->body || !r->headers ||
        uncompress((Bytef *)r->body, &len, e->z, (uLong)e->zlen) != Z_OK || len != e->len) {
        http_response_free(r);
        drop(e);                       /* unusable: forget it */
        return NULL;
    }
    r->body[len] = '\0';
    r->body_len = len;
    r->status_code = e->status;
    strcpy(r->final_url, e->url);
    memcpy(r->content_type, e->content_type, sizeof(r->content_type));
    e->stamp = ++g_clock;
    return r;
}

void pf_cache_stats(size_t *pages, size_t *compressed, size_t *original) {
    size_t p = 0, c = 0, o = 0;
    int k;
    for (k = 0; k < PF_CACHE_MAX_PAGES; k++)
        if (g_e[k].used) { p++; c += g_e[k].zlen; o += g_e[k].len; }
    if (pages) *pages = p;
    if (compressed) *compressed = c;
    if (original) *original = o;
}

void pf_cache_clear(void) {
    int k;
    for (k = 0; k < PF_CACHE_MAX_PAGES; k++) if (g_e[k].used) drop(&g_e[k]);
}
