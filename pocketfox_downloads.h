/* SPDX-License-Identifier: MIT
 * pocketfox_downloads — the Downloads window: resumable downloads with
 * progress, speed, time left, Pause / Resume, and automatic retry after
 * a dropped connection. Partial downloads survive quitting: they are
 * listed as Paused at the next launch and continue where they stopped
 * (HTTP Range requests; see http_download() in pocketfox_http.h).
 */
#ifndef POCKETFOX_DOWNLOADS_H
#define POCKETFOX_DOWNLOADS_H

#import <Cocoa/Cocoa.h>

@interface PfDownloads : NSObject

/* The one Downloads window (created on first use; its list is loaded
 * from disk then). */
+ (PfDownloads *)shared;

/* Start downloading url into ~/Downloads. headers (the response headers
 * of a fetch that turned out not to be a page, or NULL) and url give the
 * file name; a free name is picked ("file 2.zip" if "file.zip" exists).
 * Shows the window. */
- (void)downloadURL:(NSString *)url headers:(const char *)headers;

- (void)showWindow:(id)sender;

/* At quit: pause running downloads (their partial files are kept) and
 * save the list. */
- (void)saveForQuit;

/* At launch: if downloads were running when PocketFox last quit, open
 * the window; they carry on from their partial files. */
+ (void)launched;

/* The same as saveForQuit, but only if the Downloads window was used this run. */
+ (void)quitting;

@end

#endif
