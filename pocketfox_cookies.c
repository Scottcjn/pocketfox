/* SPDX-License-Identifier: MIT
 * pocketfox_cookies.c — see pocketfox_cookies.h.
 */
#include "pocketfox_cookies.h"
#include <ctype.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

typedef struct {
    int           used;
    char          name[256];
    char         *value;           /* malloc'd */
    char          domain[256];     /* lowercase, no leading dot */
    char          path[256];
    int           host_only, secure;
    time_t        expires;         /* 0: session cookie */
    unsigned long created;         /* order of creation */
} Cookie;

static Cookie          g_c[PF_COOKIES_MAX];
static unsigned long   g_seq = 0;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

/* Registrable-domain boundaries a cookie may not be scoped to. Not the
 * full Public Suffix List; the common shared ones. */
static const char *const SUFFIXES[] = {
    "co.uk", "org.uk", "ac.uk", "gov.uk", "me.uk", "ltd.uk", "plc.uk", "net.uk",
    "com.au", "net.au", "org.au", "edu.au", "gov.au", "co.nz", "org.nz", "net.nz",
    "co.jp", "ne.jp", "or.jp", "ac.jp", "go.jp", "co.kr", "or.kr", "com.cn", "net.cn",
    "org.cn", "com.tw", "com.hk", "com.sg", "co.in", "net.in", "org.in", "co.za",
    "com.br", "net.br", "org.br", "com.mx", "com.ar", "com.tr", "co.il", "com.ua",
    "github.io", "gitlab.io", "blogspot.com", "herokuapp.com", "appspot.com",
    "netlify.app", "vercel.app", "pages.dev", "workers.dev", "web.app",
    "firebaseapp.com", "azurewebsites.net", "cloudfront.net", "s3.amazonaws.com",
    "glitch.me", "fly.dev", "onrender.com", "repl.co", "neocities.org", NULL };

static void lower(char *s) { for (; *s; s++) *s = (char)tolower((unsigned char)*s); }

static int is_ip(const char *h) {
    if (strchr(h, ':')) return 1;                 /* IPv6 literal */
    for (; *h; h++) if (!isdigit((unsigned char)*h) && *h != '.') return 0;
    return 1;
}

static int is_public_suffix(const char *d) {
    int k;
    if (!strchr(d, '.')) return 1;                /* a bare TLD */
    for (k = 0; SUFFIXES[k]; k++) if (strcmp(d, SUFFIXES[k]) == 0) return 1;
    return 0;
}

/* RFC 6265 5.1.3 */
static int domain_match(const char *host, const char *domain) {
    size_t hl = strlen(host), dl = strlen(domain);
    if (strcmp(host, domain) == 0) return 1;
    return hl > dl && host[hl - dl - 1] == '.' && strcmp(host + hl - dl, domain) == 0 && !is_ip(host);
}

/* RFC 6265 5.1.4 */
static int path_match(const char *req, const char *cp) {
    size_t n = strlen(cp);
    if (strncmp(req, cp, n) != 0) return 0;
    return req[n] == '\0' || cp[n - 1] == '/' || req[n] == '/';
}

static void default_path(const char *req, char *out, size_t outsz) {
    const char *last;
    size_t n;
    if (req[0] != '/' || !(last = strrchr(req, '/')) || last == req) { snprintf(out, outsz, "/"); return; }
    n = (size_t)(last - req);
    if (n >= outsz) n = outsz - 1;
    memcpy(out, req, n);
    out[n] = '\0';
}

static void trim(char *s) {
    char *e, *b = s;
    while (*b == ' ' || *b == '\t') b++;
    if (b != s) memmove(s, b, strlen(b) + 1);
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
}

/* Days from 1970-01-01 to y-m-d (proleptic Gregorian). */
static long days_from_civil(long y, int m, int d) {
    long era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

time_t pf_cookie_parse_date(const char *s) {
    static const char *const MON[] = { "jan", "feb", "mar", "apr", "may", "jun",
                                       "jul", "aug", "sep", "oct", "nov", "dec" };
    int have_time = 0, have_day = 0, have_mon = 0, have_year = 0;
    int hh = 0, mm = 0, ss = 0, day = 0, mon = 0, k;
    long year = 0;
    const char *p = s;
    while (*p) {
        char tok[64];
        size_t n = 0;
        /* delimiters per RFC 6265 5.1.1 */
        while (*p && !(isalnum((unsigned char)*p) || *p == ':')) p++;
        while (*p && (isalnum((unsigned char)*p) || *p == ':') && n < sizeof(tok) - 1) tok[n++] = *p++;
        while (*p && (isalnum((unsigned char)*p) || *p == ':')) p++;
        tok[n] = '\0';
        if (!n) break;
        if (!have_time && sscanf(tok, "%2d:%2d:%2d", &hh, &mm, &ss) == 3 && isdigit((unsigned char)tok[0])) {
            have_time = 1; continue;
        }
        if (!have_day && isdigit((unsigned char)tok[0]) && n <= 2) {
            day = atoi(tok); have_day = 1; continue;
        }
        if (!have_mon && n >= 3) {
            for (k = 0; k < 12; k++) if (strncasecmp(tok, MON[k], 3) == 0) break;
            if (k < 12) { mon = k + 1; have_mon = 1; continue; }
        }
        if (!have_year && isdigit((unsigned char)tok[0]) && (n == 2 || n == 4)) {
            year = atol(tok); have_year = 1; continue;
        }
    }
    if (!have_time || !have_day || !have_mon || !have_year) return -1;
    if (year >= 70 && year <= 99) year += 1900;
    if (year >= 0 && year <= 69) year += 2000;
    if (day < 1 || day > 31 || year < 1601 || hh > 23 || mm > 59 || ss > 59) return -1;
    {
        long d = days_from_civil(year, mon, day);
        double t = (double)d * 86400.0 + hh * 3600 + mm * 60 + ss;
        /* 32-bit time_t (PowerPC Tiger): clamp far-future dates */
        if (sizeof(time_t) == 4 && t > 2147483647.0) return (time_t)2147483647;
        if (t < 0) return 0;
        return (time_t)t;
    }
}

static void drop(Cookie *c) { free(c->value); memset(c, 0, sizeof(*c)); }

static void purge_expired(time_t now) {
    int k;
    for (k = 0; k < PF_COOKIES_MAX; k++)
        if (g_c[k].used && g_c[k].expires && g_c[k].expires <= now) drop(&g_c[k]);
}

int pf_cookies_set(const char *host_in, const char *req_path, int https,
                   const char *set_cookie, time_t now) {
    char host[256], name[256], dom[256], path[256], attr[512];
    const char *p, *semi, *eq;
    char *value;
    size_t nl, vl;
    int secure = 0, have_maxage = 0, k, per_domain = 0;
    time_t expires = 0;
    Cookie *slot = NULL, *oldest = NULL, *same = NULL;

    if (strlen(host_in) >= sizeof(host)) return -1;
    strcpy(host, host_in);
    lower(host);

    /* name=value */
    semi = strchr(set_cookie, ';');
    if (!semi) semi = set_cookie + strlen(set_cookie);
    eq = memchr(set_cookie, '=', (size_t)(semi - set_cookie));
    if (!eq) return -1;                      /* RFC 6265bis: nameless cookies ignored */
    nl = (size_t)(eq - set_cookie);
    vl = (size_t)(semi - eq - 1);
    if (nl >= sizeof(name) || nl + vl > PF_COOKIE_MAX_BYTES) return -1;
    memcpy(name, set_cookie, nl); name[nl] = '\0'; trim(name);
    if (!name[0]) return -1;
    value = (char *)malloc(vl + 1);
    if (!value) return -1;
    memcpy(value, eq + 1, vl); value[vl] = '\0'; trim(value);
    if (strchr(name, '\r') || strchr(name, '\n') || strchr(value, '\r') || strchr(value, '\n')) {
        free(value); return -1;
    }

    dom[0] = '\0';
    default_path(req_path, path, sizeof(path));
    for (p = semi; *p == ';'; ) {
        const char *e = strchr(p + 1, ';');
        size_t al;
        char *v;
        if (!e) e = p + 1 + strlen(p + 1);
        al = (size_t)(e - p - 1);
        if (al >= sizeof(attr)) al = sizeof(attr) - 1;
        memcpy(attr, p + 1, al); attr[al] = '\0';
        p = e;
        v = strchr(attr, '=');
        if (v) *v++ = '\0'; else v = attr + strlen(attr);
        trim(attr); trim(v);
        if (!strcasecmp(attr, "expires") && !have_maxage) {
            time_t t = pf_cookie_parse_date(v);
            if (t != -1) expires = t ? t : 1;
        } else if (!strcasecmp(attr, "max-age")) {
            char *end;
            long n = strtol(v, &end, 10);
            if (*v && !*end) {
                have_maxage = 1;
                if (n <= 0) expires = 1;            /* in the past: delete */
                else expires = (n > 400L * 86400) ? now + 400L * 86400 : now + n;
            }
        } else if (!strcasecmp(attr, "domain") && v[0]) {
            if (v[0] == '.') v++;
            snprintf(dom, sizeof(dom), "%s", v);
            lower(dom);
        } else if (!strcasecmp(attr, "path") && v[0] == '/') {
            snprintf(path, sizeof(path), "%s", v);
        } else if (!strcasecmp(attr, "secure")) {
            secure = 1;
        }
    }
    /* Cap lifetime at 400 days (RFC 6265bis). */
    if (expires > 1 && expires - now > 400L * 86400) expires = now + 400L * 86400;

    if (dom[0]) {
        if (is_public_suffix(dom) && strcmp(dom, host) != 0) { free(value); return -1; }
        if (!domain_match(host, dom)) { free(value); return -1; }
        if (is_public_suffix(dom)) dom[0] = '\0';   /* host == suffix: host-only */
    }
    if (secure && !https) { free(value); return -1; }
    if (!strncmp(name, "__Secure-", 9) && !secure) { free(value); return -1; }
    if (!strncmp(name, "__Host-", 7) && (!secure || dom[0] || strcmp(path, "/") != 0)) {
        free(value); return -1;
    }

    pthread_mutex_lock(&g_lock);
    purge_expired(now);
    {
        const char *d = dom[0] ? dom : host;
        int host_only = dom[0] == '\0';
        for (k = 0; k < PF_COOKIES_MAX; k++) {
            Cookie *c = &g_c[k];
            if (!c->used) { if (!slot) slot = c; continue; }
            if (!strcmp(c->domain, d)) per_domain++;
            if (!strcmp(c->name, name) && !strcmp(c->domain, d) && !strcmp(c->path, path) &&
                c->host_only == host_only)
                same = c;
            if (!oldest || c->created < oldest->created) oldest = c;
        }
        if (same) {
            /* An insecure response may not overwrite a Secure cookie. */
            if (same->secure && !https) { pthread_mutex_unlock(&g_lock); free(value); return -1; }
            drop(same);
            slot = same;
            per_domain--;
        }
        if (expires == 1 || (expires && expires <= now)) {   /* a deletion */
            pthread_mutex_unlock(&g_lock);
            free(value);
            return 0;
        }
        if (per_domain >= PF_COOKIES_PER_DOMAIN) {
            Cookie *o = NULL;
            for (k = 0; k < PF_COOKIES_MAX; k++)
                if (g_c[k].used && !strcmp(g_c[k].domain, d) && (!o || g_c[k].created < o->created)) o = &g_c[k];
            if (o) { drop(o); slot = o; }
        }
        if (!slot) { slot = oldest; drop(slot); }
        slot->used = 1;
        snprintf(slot->name, sizeof(slot->name), "%s", name);
        slot->value = value;
        snprintf(slot->domain, sizeof(slot->domain), "%s", d);
        snprintf(slot->path, sizeof(slot->path), "%s", path);
        slot->host_only = host_only;
        slot->secure = secure;
        slot->expires = expires;
        slot->created = ++g_seq;
    }
    pthread_mutex_unlock(&g_lock);
    return 1;
}

static int cmp_cookie(const void *a, const void *b) {
    const Cookie *x = *(const Cookie *const *)a, *y = *(const Cookie *const *)b;
    size_t lx = strlen(x->path), ly = strlen(y->path);
    if (lx != ly) return lx > ly ? -1 : 1;            /* longer paths first */
    return x->created < y->created ? -1 : x->created > y->created;
}

int pf_cookies_header(const char *host_in, const char *path, int https, time_t now,
                      char *out, size_t outsz) {
    Cookie *pick[PF_COOKIES_MAX];
    char host[256];
    int n = 0, k, written = 0;
    size_t used = 0;
    if (outsz) out[0] = '\0';
    if (strlen(host_in) >= sizeof(host) || outsz == 0) return 0;
    strcpy(host, host_in);
    lower(host);
    pthread_mutex_lock(&g_lock);
    purge_expired(now);
    for (k = 0; k < PF_COOKIES_MAX; k++) {
        Cookie *c = &g_c[k];
        if (!c->used) continue;
        if (c->host_only ? strcmp(host, c->domain) != 0 : !domain_match(host, c->domain)) continue;
        if (!path_match(path, c->path)) continue;
        if (c->secure && !https) continue;
        pick[n++] = c;
    }
    qsort(pick, (size_t)n, sizeof(pick[0]), cmp_cookie);
    for (k = 0; k < n; k++) {
        size_t need = strlen(pick[k]->name) + 1 + strlen(pick[k]->value) + (used ? 2 : 0);
        if (used + need + 1 > outsz) break;          /* header full: send what fits */
        used += (size_t)snprintf(out + used, outsz - used, "%s%s=%s",
                                 used ? "; " : "", pick[k]->name, pick[k]->value);
        written++;
    }
    pthread_mutex_unlock(&g_lock);
    return written;
}

int pf_cookies_save(const char *file, time_t now) {
    char tmp[1024];
    FILE *f;
    int fd, k, n = 0;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", file) >= (int)sizeof(tmp)) return -1;
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    f = fdopen(fd, "w");
    if (!f) { close(fd); return -1; }
    fprintf(f, "# PocketFox cookies: domain host_only path secure expires name value\n");
    pthread_mutex_lock(&g_lock);
    purge_expired(now);
    for (k = 0; k < PF_COOKIES_MAX; k++) {
        Cookie *c = &g_c[k];
        if (!c->used || !c->expires) continue;       /* session cookies end with the app */
        fprintf(f, "%s\t%d\t%s\t%d\t%ld\t%s\t%s\n", c->domain, c->host_only, c->path,
                c->secure, (long)c->expires, c->name, c->value);
        n++;
    }
    pthread_mutex_unlock(&g_lock);
    if (fclose(f) != 0 || rename(tmp, file) != 0) { unlink(tmp); return -1; }
    return n;
}

int pf_cookies_load(const char *file, time_t now) {
    FILE *f = fopen(file, "r");
    char line[PF_COOKIE_MAX_BYTES + 1024];
    int n = 0;
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        char *fld[7], *p = line;
        int k;
        Cookie *slot = NULL;
        if (line[0] == '#') continue;
        line[strcspn(line, "\r\n")] = '\0';
        for (k = 0; k < 7; k++) {
            fld[k] = p;
            if (k < 6) { p = strchr(p, '\t'); if (!p) break; *p++ = '\0'; }
        }
        if (k < 7 || atol(fld[4]) <= now || strlen(fld[0]) >= 256 || strlen(fld[2]) >= 256 ||
            strlen(fld[5]) >= 256 || strlen(fld[5]) + strlen(fld[6]) > PF_COOKIE_MAX_BYTES)
            continue;
        pthread_mutex_lock(&g_lock);
        for (k = 0; k < PF_COOKIES_MAX; k++) if (!g_c[k].used) { slot = &g_c[k]; break; }
        if (slot && (slot->value = strdup(fld[6])) != NULL) {
            slot->used = 1;
            strcpy(slot->domain, fld[0]);
            slot->host_only = atoi(fld[1]) != 0;
            strcpy(slot->path, fld[2]);
            slot->secure = atoi(fld[3]) != 0;
            slot->expires = (time_t)atol(fld[4]);
            strcpy(slot->name, fld[5]);
            slot->created = ++g_seq;
            n++;
        }
        pthread_mutex_unlock(&g_lock);
        if (!slot) break;
    }
    fclose(f);
    return n;
}

size_t pf_cookies_count(void) {
    size_t n = 0;
    int k;
    pthread_mutex_lock(&g_lock);
    for (k = 0; k < PF_COOKIES_MAX; k++) n += g_c[k].used != 0;
    pthread_mutex_unlock(&g_lock);
    return n;
}

void pf_cookies_clear(void) {
    int k;
    pthread_mutex_lock(&g_lock);
    for (k = 0; k < PF_COOKIES_MAX; k++) if (g_c[k].used) drop(&g_c[k]);
    pthread_mutex_unlock(&g_lock);
}
