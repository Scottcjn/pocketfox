/* SPDX-License-Identifier: MIT
 *   cc -std=c99 -I.. test_history.c ../pocketfox_history.c
 */
#include "../pocketfox_history.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <sys/stat.h>

static int fails = 0;
static const time_t NOW = 1764900000;   /* 2025-12-05 */
#define DAY 86400
#define CHECK(cond, label) do { int ok_ = (cond); \
    printf(ok_ ? "  PASS: %s\n" : "  FAIL: %s\n", label); if (!ok_) fails++; } while (0)

static const char *url_at(size_t i) {
    const char *u = NULL;
    return pf_history_get(i, &u, NULL, NULL) == 0 ? u : "(none)";
}
static const char *title_at(size_t i) {
    const char *t = NULL;
    return pf_history_get(i, NULL, &t, NULL) == 0 ? t : "(none)";
}

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (f) { fputs(text, f); fclose(f); }
}

int main(void) {
    char file[300], tmpfile_[340], buf[4096];
    const char *tmpdir = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    int k;

    /* ordering and dedupe */
    pf_history_clear();
    CHECK(pf_history_visit("http://a.example/", "A", NOW) == 1, "new entry returns 1");
    CHECK(pf_history_visit("https://b.example/", "B", NOW + 1) == 1, "second new entry");
    CHECK(pf_history_visit("http://c.example/", "C", NOW + 2) == 1, "third new entry");
    CHECK(pf_history_count() == 3, "three entries");
    CHECK(strcmp(url_at(0), "http://c.example/") == 0 && strcmp(url_at(2), "http://a.example/") == 0,
          "most recent first");
    CHECK(pf_history_visit("http://a.example/", "A2", NOW + 3) == 0, "revisit returns 0");
    CHECK(pf_history_count() == 3 && strcmp(url_at(0), "http://a.example/") == 0, "revisit moves to front, no duplicate");
    CHECK(strcmp(url_at(1), "http://c.example/") == 0 && strcmp(url_at(2), "https://b.example/") == 0,
          "others keep their order");
    CHECK(strcmp(title_at(0), "A2") == 0, "revisit updates the title");
    CHECK(pf_history_visits(0) == 2 && pf_history_visits(1) == 1, "visit count incremented");
    pf_history_visit("http://a.example/", "", NOW + 4);
    CHECK(strcmp(title_at(0), "A2") == 0, "empty new title keeps the old one");
    pf_history_visit("http://a.example/", NULL, NOW + 5);
    CHECK(strcmp(title_at(0), "A2") == 0 && pf_history_visits(0) == 4, "NULL title keeps the old one");
    {
        time_t w = 0;
        pf_history_get(0, NULL, NULL, &w);
        CHECK(w == NOW + 5, "visit time updated");
    }
    pf_history_visit("http://z.example/", NULL, NOW + 6);
    CHECK(strcmp(title_at(0), "") == 0, "NULL title on a new entry is empty");
    CHECK(pf_history_get(99, NULL, NULL, NULL) == -1 && pf_history_get(pf_history_count(), NULL, NULL, NULL) == -1,
          "get out of range is -1");
    CHECK(pf_history_get(0, NULL, NULL, NULL) == 0, "get with all NULL out pointers is fine");
    CHECK(pf_history_visits(999) == 0, "visits out of range is 0");

    /* cap */
    pf_history_clear();
    for (k = 0; k < PF_HISTORY_MAX + 5; k++) {
        char u[64];
        snprintf(u, sizeof(u), "http://site%d.example/", k);
        pf_history_visit(u, "t", NOW + k);
    }
    CHECK(pf_history_count() == PF_HISTORY_MAX, "capped at PF_HISTORY_MAX");
    CHECK(strcmp(url_at(0), "http://site204.example/") == 0, "newest kept at the front");
    CHECK(strcmp(url_at(PF_HISTORY_MAX - 1), "http://site5.example/") == 0, "oldest five dropped");
    CHECK(pf_history_visit("http://site0.example/", "t", NOW + 999) == 1, "a dropped URL is new again");
    CHECK(pf_history_count() == PF_HISTORY_MAX, "still capped after another insert");

    /* refusals */
    pf_history_clear();
    CHECK(pf_history_visit("javascript:alert(1)", "x", NOW) == -1, "javascript: refused");
    CHECK(pf_history_visit("file:///etc/passwd", "x", NOW) == -1, "file: refused");
    CHECK(pf_history_visit("ftp://a.example/", "x", NOW) == -1, "ftp: refused");
    CHECK(pf_history_visit("", "x", NOW) == -1, "empty URL refused");
    CHECK(pf_history_visit(NULL, "x", NOW) == -1, "NULL URL refused");
    CHECK(pf_history_visit("http://", "x", NOW) == -1 && pf_history_visit("https://", "x", NOW) == -1,
          "scheme with no host refused");
    CHECK(pf_history_visit("http://a.example/\nx", "x", NOW) == -1, "newline in URL refused");
    CHECK(pf_history_visit("http://a.example/\tx", "x", NOW) == -1, "tab in URL refused");
    CHECK(pf_history_visit("http://a.example/\x7f", "x", NOW) == -1, "DEL in URL refused");
    CHECK(pf_history_visit("http://a.example/\x01", "x", NOW) == -1, "control char in URL refused");
    {
        static char longurl[PF_HISTORY_URL_MAX + 16];
        memset(longurl, 'a', sizeof(longurl));
        memcpy(longurl, "http://", 7);
        longurl[PF_HISTORY_URL_MAX - 1] = '\0';          /* 2047 bytes: fits */
        CHECK(pf_history_visit(longurl, "x", NOW) == 1, "2047-byte URL accepted");
        longurl[PF_HISTORY_URL_MAX - 1] = 'a';
        longurl[PF_HISTORY_URL_MAX] = '\0';              /* 2048 bytes: too long */
        CHECK(pf_history_visit(longurl, "x", NOW) == -1, "2048-byte URL refused");
    }
    CHECK(pf_history_count() == 1, "refused URLs left no trace");
    pf_history_clear();
    CHECK(pf_history_visit("HTTP://A.example/", "x", NOW) == 1, "upper-case scheme accepted");

    /* title sanitizing */
    pf_history_clear();
    pf_history_visit("http://t.example/", "a\tb\r\nc\x01" "d\x7f" "e", NOW);
    CHECK(strcmp(title_at(0), "a b  c d e") == 0, "control chars in title become spaces");
    {
        char t[600];
        int ok;
        /* 254 'a' + e-acute (2 bytes) = 256 bytes: the cut at 255 would split it */
        memset(t, 'a', 254); strcpy(t + 254, "\xC3\xA9" "zzz");
        pf_history_visit("http://t.example/1", t, NOW);
        CHECK(strlen(title_at(0)) == 254 && title_at(0)[253] == 'a', "2-byte char not split at the limit");
        /* 255 'a' + e-acute: the cut falls exactly before the character */
        memset(t, 'a', 255); strcpy(t + 255, "\xC3\xA9");
        pf_history_visit("http://t.example/2", t, NOW);
        CHECK(strlen(title_at(0)) == 255, "cut exactly at a character boundary keeps 255 bytes");
        /* 253 'a' + e-acute = 255 bytes: fits whole */
        memset(t, 'a', 253); strcpy(t + 253, "\xC3\xA9");
        pf_history_visit("http://t.example/3", t, NOW);
        CHECK(strlen(title_at(0)) == 255 && (unsigned char)title_at(0)[254] == 0xA9, "character that fits is kept whole");
        /* 3-byte char (euro) starting at 253: needs 253..255, limit 255 -> dropped */
        memset(t, 'a', 253); strcpy(t + 253, "\xE2\x82\xAC" "z");
        pf_history_visit("http://t.example/4", t, NOW);
        CHECK(strlen(title_at(0)) == 253, "3-byte char not split");
        /* 4-byte char starting at 252 */
        memset(t, 'a', 252); strcpy(t + 252, "\xF0\x9F\x98\x80" "zz");
        pf_history_visit("http://t.example/5", t, NOW);
        CHECK(strlen(title_at(0)) == 252, "4-byte char not split");
        /* a long run of multibyte characters ends on a boundary */
        for (k = 0; k < 300; k++) { t[2 * k] = (char)0xC3; t[2 * k + 1] = (char)0xA9; }
        t[600 - 1] = '\0';
        pf_history_visit("http://t.example/6", t, NOW);
        {
            const char *s = title_at(0);
            size_t n = strlen(s), j;
            ok = (n % 2 == 0) && n <= 254;
            for (j = 0; ok && j < n; j += 2)
                if ((unsigned char)s[j] != 0xC3 || (unsigned char)s[j + 1] != 0xA9) ok = 0;
            CHECK(ok, "run of 2-byte characters ends on a boundary");
        }
        memset(t, 'b', 599); t[599] = '\0';
        pf_history_visit("http://t.example/7", t, NOW);
        CHECK(strlen(title_at(0)) == 255, "plain long title truncated to 255 bytes");
    }

    /* search */
    pf_history_clear();
    pf_history_visit("http://one.example/Apple", "Fruit stand", NOW);
    pf_history_visit("https://two.example/", "Big APPLE news", NOW + 1);
    pf_history_visit("https://three.example/", "Pears", NOW + 2);
    {
        size_t idx[8];
        size_t n = pf_history_search("apple", idx, 8);
        CHECK(n == 2 && idx[0] == 1 && idx[1] == 2, "search matches title and URL, case-insensitive, recent first");
        CHECK(pf_history_search("apple", idx, 1) == 1 && idx[0] == 1, "search honours max");
        CHECK(pf_history_search("zebra", idx, 8) == 0, "search with no match");
        CHECK(pf_history_search("", idx, 8) == 0 && pf_history_search(NULL, idx, 8) == 0, "empty/NULL needle matches nothing");
        CHECK(pf_history_search("three.EXAMPLE", idx, 8) == 1 && idx[0] == 0, "search matches the URL");
        CHECK(pf_history_search("a very long needle that cannot fit in any entry at all", idx, 8) == 0,
              "needle longer than the text");
    }

    /* remove, clear */
    CHECK(pf_history_remove("https://two.example/") == 1 && pf_history_count() == 2, "remove returns 1");
    CHECK(strcmp(url_at(0), "https://three.example/") == 0 && strcmp(url_at(1), "http://one.example/Apple") == 0,
          "remove keeps the order of the rest");
    CHECK(pf_history_remove("https://two.example/") == 0 && pf_history_remove(NULL) == 0, "remove of a missing URL is 0");
    CHECK(pf_history_remove("http://one.example/Apple") == 1 && pf_history_remove("https://three.example/") == 1 &&
          pf_history_count() == 0, "remove the last entries");
    pf_history_visit("http://x.example/", "x", NOW);
    pf_history_clear();
    CHECK(pf_history_count() == 0 && pf_history_get(0, NULL, NULL, NULL) == -1, "clear empties the history");

    /* save / load round trip */
    snprintf(file, sizeof(file), "%s/pf_history_test.%d", tmpdir, (int)getpid());
    snprintf(tmpfile_, sizeof(tmpfile_), "%s.tmp", file);
    pf_history_clear();
    pf_history_visit("http://a.example/", "Alpha", NOW - 3 * DAY);
    pf_history_visit("https://b.example/x?q=1&r=2#f", "B \xC3\xA9t\xC3\xA9", NOW - 2 * DAY);
    pf_history_visit("http://c.example/", NULL, NOW - DAY);
    pf_history_visit("http://a.example/", "Alpha 2", NOW);
    {
        struct stat st;
        int saved = pf_history_save(file);
        CHECK(saved == 3, "save returns the number of entries");
        CHECK(access(tmpfile_, F_OK) != 0, "no .tmp file left behind");
        CHECK(stat(file, &st) == 0 && (st.st_mode & 0777) == 0600, "file mode is 0600");
        pf_history_clear();
        CHECK(pf_history_load(file, NOW) == 3 && pf_history_count() == 3, "load returns the number of entries");
        CHECK(strcmp(url_at(0), "http://a.example/") == 0 && strcmp(title_at(0), "Alpha 2") == 0 &&
              strcmp(url_at(1), "http://c.example/") == 0 && strcmp(title_at(1), "") == 0 &&
              strcmp(url_at(2), "https://b.example/x?q=1&r=2#f") == 0 &&
              strcmp(title_at(2), "B \xC3\xA9t\xC3\xA9") == 0, "order, URLs and titles round-trip");
        {
            time_t w0 = 0, w2 = 0;
            pf_history_get(0, NULL, NULL, &w0);
            pf_history_get(2, NULL, NULL, &w2);
            CHECK(w0 == NOW && w2 == NOW - 2 * DAY, "times round-trip");
        }
        CHECK(pf_history_visits(0) == 2 && pf_history_visits(1) == 1, "visit counts round-trip");
        CHECK(pf_history_load(file, NOW) == 3 && pf_history_count() == 3, "loading again replaces, does not duplicate");
    }

    /* load: malformed, old, refused, duplicates */
    snprintf(buf, sizeof(buf),
        "# header\n"
        "%ld\t1\thttp://ok1.example/\tFirst\n"
        "garbage line without tabs\n"
        "%ld\t1\thttp://old.example/\tToo old\n"
        "notanumber\t1\thttp://bad1.example/\tx\n"
        "%ld\tzero\thttp://bad2.example/\tx\n"
        "%ld\t0\thttp://bad3.example/\tzero count\n"
        "%ld\t1\n"
        "%ld\t1\tjavascript:alert(1)\tx\n"
        "%ld\t1\tftp://f.example/\tx\n"
        "%ld\t3\thttp://ok1.example/\tDuplicate\n"
        "%ld\t2\thttp://ok2.example/\ttab\tin\ttitle\n"
        "%ld\t1\thttp://notitle.example/\n"
        "\n"
        "%ld\t1\thttp://edge.example/\tJust inside\n"
        "%ld\t1\thttp://edge2.example/\tJust outside\n",
        (long)(NOW - DAY), (long)(NOW - 91 * DAY), (long)NOW, (long)NOW, (long)NOW, (long)NOW,
        (long)NOW, (long)NOW, (long)(NOW - 2 * DAY), (long)NOW, (long)(NOW - 89 * DAY),
        (long)(NOW - 91 * DAY));
    write_file(file, buf);
    pf_history_clear();
    {
        int n = pf_history_load(file, NOW);
        CHECK(n == 4 && pf_history_count() == 4, "load keeps only the good, recent, unique lines");
        CHECK(strcmp(url_at(0), "http://ok1.example/") == 0 && strcmp(title_at(0), "First") == 0 &&
              pf_history_visits(0) == 1, "first of a duplicate pair wins");
        CHECK(strcmp(url_at(1), "http://ok2.example/") == 0 && strcmp(title_at(1), "tab in title") == 0,
              "extra tabs in the title become spaces");
        CHECK(strcmp(url_at(2), "http://notitle.example/") == 0 && strcmp(title_at(2), "") == 0,
              "a line with no title field is tolerated");
        CHECK(strcmp(url_at(3), "http://edge.example/") == 0, "89-day-old entry kept, 91-day-old skipped");
    }
    {
        /* a very long line must not desynchronise the lines after it */
        static char big[6000];
        memset(big, 'a', sizeof(big));
        memcpy(big, "1764900000\t1\thttp://", 20);
        big[5000] = '\n';
        snprintf(big + 5001, sizeof(big) - 5001, "%ld\t1\thttp://after.example/\tAfter\n", (long)NOW);
        write_file(file, big);
        CHECK(pf_history_load(file, NOW) == 1 && strcmp(url_at(0), "http://after.example/") == 0,
              "over-long line skipped, next line still read");
    }
    {
        /* more lines than the cap: stop at PF_HISTORY_MAX */
        FILE *f = fopen(file, "w");
        int n;
        for (k = 0; f && k < PF_HISTORY_MAX + 20; k++)
            fprintf(f, "%ld\t1\thttp://s%d.example/\tt\n", (long)NOW, k);
        if (f) fclose(f);
        n = pf_history_load(file, NOW);
        CHECK(n == PF_HISTORY_MAX && strcmp(url_at(0), "http://s0.example/") == 0, "load stops at the cap");
    }
    CHECK(pf_history_load("/nonexistent-dir-pf/none.txt", NOW) == -1, "load of a missing file is -1");

    /* save failures */
    pf_history_clear();
    pf_history_visit("http://a.example/", "A", NOW);
    CHECK(pf_history_save("/nonexistent-dir-pf/history.txt") == -1, "save to an unwritable path returns -1");
    CHECK(access("/nonexistent-dir-pf/history.txt.tmp", F_OK) != 0, "no tmp file after a failed save");
    CHECK(pf_history_save(NULL) == -1, "save to NULL path returns -1");
    {
        /* rename fails (target is a directory): tmp must be removed */
        char dir[300];
        snprintf(dir, sizeof(dir), "%s/pf_history_dir.%d", tmpdir, (int)getpid());
        mkdir(dir, 0700);
        snprintf(tmpfile_, sizeof(tmpfile_), "%s.tmp", dir);
        CHECK(pf_history_save(dir) == -1 && access(tmpfile_, F_OK) != 0, "failed rename removes the tmp file");
        rmdir(dir);
    }
    {
        /* a failed save leaves the previous file intact */
        pf_history_save(file);
        pf_history_clear();
        CHECK(pf_history_load(file, NOW) == 1, "previous file still loads after other failures");
    }
    unlink(file);
    pf_history_clear();

    {
        /* address-bar completion */
        char out[PF_HISTORY_URL_MAX];
        char small[8];
        pf_history_clear();
        pf_history_visit("https://www.example.org/a/b", "Ex", NOW);
        pf_history_visit("https://en.wikipedia.org/wiki/PowerPC", "PPC", NOW + 1);
        pf_history_visit("http://info.cern.ch/hypertext/", "CERN", NOW + 2);
        CHECK(pf_history_complete("en.w", out, sizeof(out)) == 1 &&
              strcmp(out, "en.wikipedia.org") == 0, "completes to the host first");
        CHECK(pf_history_complete("En.W", out, sizeof(out)) == 1 &&
              strcmp(out, "En.Wikipedia.org") == 0, "ignores case, keeps what was typed");
        CHECK(pf_history_complete("en.wikipedia.org/w", out, sizeof(out)) == 1 &&
              strcmp(out, "en.wikipedia.org/wiki/PowerPC") == 0, "with a '/' completes the whole URL");
        CHECK(pf_history_complete("en.wikipedia.org", out, sizeof(out)) == 0 && out[0] == '\0',
              "nothing added: no completion");
        CHECK(pf_history_complete("exa", out, sizeof(out)) == 1 &&
              strcmp(out, "example.org") == 0, "skips www.");
        CHECK(pf_history_complete("www.ex", out, sizeof(out)) == 1 &&
              strcmp(out, "www.example.org") == 0, "www. typed matches too");
        CHECK(pf_history_complete("http://in", out, sizeof(out)) == 1 &&
              strcmp(out, "http://info.cern.ch/hypertext/") == 0, "scheme typed: whole URL");
        CHECK(pf_history_complete("e", out, sizeof(out)) == 0, "one character: no completion");
        CHECK(pf_history_complete("en wiki", out, sizeof(out)) == 0, "a space means a search");
        CHECK(pf_history_complete("zz", out, sizeof(out)) == 0, "no match");
        CHECK(pf_history_complete(NULL, out, sizeof(out)) == 0, "NULL typed");
        CHECK(pf_history_complete("en.w", small, sizeof(small)) == 0 && small[0] == '\0',
              "too long for out: no completion, no overflow");
        pf_history_visit("https://en.m.wikipedia.org/", "mobile", NOW + 3);
        CHECK(pf_history_complete("en.", out, sizeof(out)) == 1 &&
              strcmp(out, "en.m.wikipedia.org") == 0, "most recent match wins");
        pf_history_clear();
    }

    printf("\n%s\n", fails == 0 ? "ALL PASS" : "FAILED");
    return fails ? 1 : 0;
}
