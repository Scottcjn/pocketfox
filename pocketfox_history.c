/* SPDX-License-Identifier: MIT
 * pocketfox_history.c — see pocketfox_history.h.
 */
#include "pocketfox_history.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char          url[PF_HISTORY_URL_MAX];
    char          title[PF_HISTORY_TITLE_MAX];
    time_t        when;
    unsigned long count;
} Entry;

static Entry  g_e[PF_HISTORY_MAX];   /* g_e[0] is the most recent */
static size_t g_n = 0;

static int has_prefix(const char *s, const char *prefix) {
    for (; *prefix; s++, prefix++) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != *prefix) return 0;
    }
    return 1;
}

/* A URL we record: http(s) with something after the scheme, short, and no
 * control characters (they would break the file format and the menu). */
static int url_ok(const char *url) {
    const unsigned char *p;
    size_t n;
    if (!url) return 0;
    n = strlen(url);
    if (n == 0 || n >= PF_HISTORY_URL_MAX) return 0;
    if (has_prefix(url, "http://")) { if (n == 7) return 0; }
    else if (has_prefix(url, "https://")) { if (n == 8) return 0; }
    else return 0;
    for (p = (const unsigned char *)url; *p; p++)
        if (*p < 0x20 || *p == 0x7F) return 0;
    return 1;
}

/* Control characters become spaces; cut at a character boundary so a
 * multi-byte UTF-8 character is never split. */
static void clean_title(char *out, const char *title) {
    size_t n, k;
    if (!title) title = "";
    n = strlen(title);
    if (n >= PF_HISTORY_TITLE_MAX) {
        n = PF_HISTORY_TITLE_MAX - 1;
        while (n > 0 && ((unsigned char)title[n] & 0xC0) == 0x80) n--;
    }
    for (k = 0; k < n; k++) {
        unsigned char c = (unsigned char)title[k];
        out[k] = (c < 0x20 || c == 0x7F) ? ' ' : (char)c;
    }
    out[n] = '\0';
}

static int find(const char *url) {
    size_t k;
    for (k = 0; k < g_n; k++) if (strcmp(g_e[k].url, url) == 0) return (int)k;
    return -1;
}

static void move_to_front(size_t i) {
    Entry tmp;
    if (i == 0) return;
    tmp = g_e[i];
    memmove(&g_e[1], &g_e[0], i * sizeof(Entry));
    g_e[0] = tmp;
}

int pf_history_visit(const char *url, const char *title, time_t now) {
    char clean[PF_HISTORY_TITLE_MAX];
    int i;
    if (!url_ok(url)) return -1;
    clean_title(clean, title);
    i = find(url);
    if (i >= 0) {
        move_to_front((size_t)i);
        if (clean[0]) strcpy(g_e[0].title, clean);
        g_e[0].when = now;
        g_e[0].count++;
        return 0;
    }
    if (g_n == PF_HISTORY_MAX) g_n--;            /* drop the oldest */
    memmove(&g_e[1], &g_e[0], g_n * sizeof(Entry));
    g_n++;
    strcpy(g_e[0].url, url);
    strcpy(g_e[0].title, clean);
    g_e[0].when = now;
    g_e[0].count = 1;
    return 1;
}

size_t pf_history_count(void) { return g_n; }

int pf_history_get(size_t i, const char **url, const char **title, time_t *when) {
    if (i >= g_n) return -1;
    if (url) *url = g_e[i].url;
    if (title) *title = g_e[i].title;
    if (when) *when = g_e[i].when;
    return 0;
}

unsigned long pf_history_visits(size_t i) { return i < g_n ? g_e[i].count : 0; }

int pf_history_remove(const char *url) {
    int i;
    if (!url || (i = find(url)) < 0) return 0;
    memmove(&g_e[i], &g_e[i + 1], (g_n - (size_t)i - 1) * sizeof(Entry));
    g_n--;
    return 1;
}

void pf_history_clear(void) { g_n = 0; }

static int contains_ci(const char *hay, const char *needle) {
    size_t nl = strlen(needle), k, j;
    size_t hl = strlen(hay);
    if (nl > hl) return 0;
    for (k = 0; k + nl <= hl; k++) {
        for (j = 0; j < nl; j++) {
            char a = hay[k + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) break;
        }
        if (j == nl) return 1;
    }
    return 0;
}

size_t pf_history_search(const char *needle, size_t *out_idx, size_t max) {
    size_t k, n = 0;
    if (!needle || !needle[0] || !out_idx) return 0;
    for (k = 0; k < g_n && n < max; k++)
        if (contains_ci(g_e[k].url, needle) || contains_ci(g_e[k].title, needle))
            out_idx[n++] = k;
    return n;
}

static int prefix_ci(const char *s, const char *prefix, size_t n) {
    size_t k;
    for (k = 0; k < n; k++) {
        char a = s[k], b = prefix[k];
        if (!a) return 0;
        if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
        if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
        if (a != b) return 0;
    }
    return 1;
}

int pf_history_complete(const char *typed, char *out, size_t outsz) {
    size_t tl, k, f;
    int has_slash;
    if (!out || outsz == 0) return 0;
    out[0] = '\0';
    if (!typed) return 0;
    tl = strlen(typed);
    if (tl < 2) return 0;
    for (k = 0; k < tl; k++)
        if ((unsigned char)typed[k] <= ' ') return 0;   /* a search, or junk */
    has_slash = strchr(typed, '/') != NULL;
    for (k = 0; k < g_n; k++) {
        const char *forms[3];
        forms[0] = g_e[k].url;
        forms[1] = has_prefix(g_e[k].url, "https://") ? g_e[k].url + 8
                 : has_prefix(g_e[k].url, "http://") ? g_e[k].url + 7 : NULL;
        forms[2] = forms[1] && has_prefix(forms[1], "www.") ? forms[1] + 4 : NULL;
        for (f = 0; f < 3; f++) {
            const char *u = forms[f];
            size_t end;
            if (!u || !prefix_ci(u, typed, tl)) continue;
            end = strlen(u);
            if (!has_slash && f > 0) {            /* stop at the end of the host */
                const char *slash = strchr(u, '/');
                if (slash) end = (size_t)(slash - u);
            }
            if (end <= tl || end >= outsz) continue;
            memcpy(out, typed, tl);               /* keep what was typed, as typed */
            memcpy(out + tl, u + tl, end - tl);
            out[end] = '\0';
            return 1;
        }
    }
    return 0;
}

int pf_history_save(const char *path) {
    char tmp[1024];
    FILE *f;
    int fd, bad = 0;
    size_t k;
    if (!path || snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -1;
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return -1;
    f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return -1; }
    if (fprintf(f, "# PocketFox history: time count url title\n") < 0) bad = 1;
    for (k = 0; k < g_n && !bad; k++)
        if (fprintf(f, "%ld\t%lu\t%s\t%s\n", (long)g_e[k].when, g_e[k].count,
                    g_e[k].url, g_e[k].title) < 0) bad = 1;
    if (fflush(f) != 0) bad = 1;
    if (ferror(f)) bad = 1;
    if (fclose(f) != 0) bad = 1;
    if (bad || rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return (int)g_n;
}

int pf_history_load(const char *path, time_t now) {
    FILE *f;
    char line[PF_HISTORY_URL_MAX + PF_HISTORY_TITLE_MAX + 64];
    time_t oldest = now - (time_t)PF_HISTORY_MAX_AGE_DAYS * 86400;
    if (!path || !(f = fopen(path, "r"))) return -1;
    g_n = 0;
    while (g_n < PF_HISTORY_MAX && fgets(line, sizeof(line), f)) {
        char *t1, *t2, *t3, *end, clean[PF_HISTORY_TITLE_MAX];
        long when;
        unsigned long count;
        size_t len = strlen(line);
        if (len > 0 && line[len - 1] != '\n' && !feof(f)) {
            int c;                                /* over-long line: skip the rest */
            while ((c = fgetc(f)) != EOF && c != '\n') { }
            continue;
        }
        if (line[0] == '#') continue;
        line[strcspn(line, "\r\n")] = '\0';
        t1 = strchr(line, '\t');
        t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
        if (!t2) continue;
        *t1 = *t2 = '\0';
        if (t3) *t3++ = '\0';                     /* a missing title is tolerated */
        when = strtol(line, &end, 10);
        if (end == line || *end) continue;
        count = strtoul(t1 + 1, &end, 10);
        if (end == t1 + 1 || *end || count == 0) continue;
        if ((time_t)when < oldest) continue;
        if (!url_ok(t2 + 1) || find(t2 + 1) >= 0) continue;
        clean_title(clean, t3);
        strcpy(g_e[g_n].url, t2 + 1);
        strcpy(g_e[g_n].title, clean);
        g_e[g_n].when = (time_t)when;
        g_e[g_n].count = count;
        g_n++;
    }
    fclose(f);
    return (int)g_n;
}
