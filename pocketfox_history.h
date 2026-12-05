/* SPDX-License-Identifier: MIT
 * pocketfox_history — a small persistent browsing history: the pages visited,
 * most recent first, for a History menu and for suggestions in the address bar.
 *
 * Only http:// and https:// pages are recorded. At most PF_HISTORY_MAX
 * entries are kept (the oldest is dropped), and entries older than
 * PF_HISTORY_MAX_AGE_DAYS are skipped when the file is loaded.
 *
 * Not thread-safe: call it from the main thread only.
 */
#ifndef POCKETFOX_HISTORY_H
#define POCKETFOX_HISTORY_H

#include <stddef.h>
#include <time.h>

#define PF_HISTORY_MAX           200
#define PF_HISTORY_MAX_AGE_DAYS  90
#define PF_HISTORY_URL_MAX       2048   /* buffer size: a URL is < 2048 bytes */
#define PF_HISTORY_TITLE_MAX     256    /* buffer size: a title is < 256 bytes */

/* Record a visit to url at time now. A URL already present gets the new
 * title (if not empty), the new time and one more visit, and moves to the
 * front. Control characters in the title become spaces; a title that is too
 * long is cut at a UTF-8 character boundary. title may be NULL.
 * Returns 1 new entry, 0 existing entry updated, -1 refused (URL empty, too
 * long, not http:// or https://, or containing a control character). */
int pf_history_visit(const char *url, const char *title, time_t now);

/* Entry i, 0 = most recent. Any out pointer may be NULL. The strings stay
 * valid until the next call that changes the history. Returns 0, or -1 if i
 * is out of range. */
int    pf_history_get(size_t i, const char **url, const char **title, time_t *when);
size_t pf_history_count(void);

/* Number of visits recorded for entry i (0 if out of range). */
unsigned long pf_history_visits(size_t i);

/* Remove one URL. Returns 1 removed, 0 not present. */
int  pf_history_remove(const char *url);
void pf_history_clear(void);

/* Case-insensitive (ASCII) substring match on URL or title. Writes up to max
 * matching indexes, most recent first, to out_idx and returns how many. */
size_t pf_history_search(const char *needle, size_t *out_idx, size_t max);

/* Address-bar completion: the most recent history URL that starts with
 * typed (ignoring case, and ignoring a leading "http://", "https://" or
 * "www." on the URL). out gets typed followed by the rest of that URL, so
 * the caller can select what was added. If typed has no '/', the
 * completion stops at the end of the host ("en.w" -> "en.wikipedia.org"),
 * the way browsers complete a site before its pages. Nothing is completed
 * for fewer than 2 characters, for text with a space (a search), or when
 * the URL would add nothing. Returns 1 completed, 0 not (out = ""). */
int pf_history_complete(const char *typed, char *out, size_t outsz);

/* Save to / load from a text file (created mode 0600): a comment line, then
 * "time<TAB>count<TAB>url<TAB>title" per line, most recent first.
 * Save returns the number of entries written, -1 on error (nothing is left
 * behind but the old file). Load replaces the history in memory and returns
 * the number of entries kept, -1 if the file cannot be opened; malformed
 * lines, refused URLs, duplicates and entries older than the age limit are
 * skipped. */
int pf_history_save(const char *path);
int pf_history_load(const char *path, time_t now);

#endif
