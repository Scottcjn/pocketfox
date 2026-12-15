/* SPDX-License-Identifier: MIT
 * pocketfox_downloads — the Downloads window. See pocketfox_downloads.h.
 *
 * Each download runs http_download() on its own thread, with its own
 * connection, so pages keep loading meanwhile. Progress comes back to the
 * main thread at most ~10 times a second. Pause = cancel the transfer but
 * keep "<file>.part"; Resume = http_download(..., PF_DL_RESUME), which
 * asks the server only for the missing bytes.
 */
#import "pocketfox_downloads.h"
#include <sys/time.h>
#include <unistd.h>
#include "pocketfox_http.h"

#define MAX_RUNNING   2      /* at once; the rest wait their turn */
#define MAX_RETRIES   5      /* automatic resumes after a dropped connection */
#define ROW_H         58.0f

enum { DL_QUEUED, DL_RUNNING, DL_PAUSED, DL_DONE, DL_FAILED };

static double now_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static NSString *size_str(long long n) {
    if (n < 0) return @"?";
    if (n < 1024) return [NSString stringWithFormat:@"%lld bytes", n];
    if (n < 1024 * 1024) return [NSString stringWithFormat:@"%.0f KB", n / 1024.0];
    if (n < 1024LL * 1024 * 1024) return [NSString stringWithFormat:@"%.1f MB", n / 1048576.0];
    return [NSString stringWithFormat:@"%.2f GB", n / 1073741824.0];
}

static NSString *time_str(double s) {
    long t = (long)(s + 0.5);
    if (t < 60) return [NSString stringWithFormat:@"%ld s", t];
    if (t < 3600) return [NSString stringWithFormat:@"%ld:%02ld", t / 60, t % 60];
    return [NSString stringWithFormat:@"%ld:%02ld:%02ld", t / 3600, (t / 60) % 60, t % 60];
}

/* The list's document view: rows from the top down. */
@interface PfFlippedView : NSView
@end
@implementation PfFlippedView
- (BOOL)isFlipped { return YES; }
@end

/* ---- One download ---- */

@interface PfDownload : NSObject {
@public
    NSString *url, *path, *error;
    int       state;
    long long got, total;          /* bytes; total -1 = unknown */
    double    speed;               /* bytes/s, smoothed */
    double    lastT;
    long long lastGot;
    int       retries;
    volatile int cancel;
    int       discard;             /* restart from zero (Retry after a hard failure) */
    /* the row */
    NSView              *row;
    NSTextField         *nameLabel, *infoLabel;
    NSProgressIndicator *bar;
    NSButton            *pauseBtn, *stopBtn, *showBtn;
}
@end

@implementation PfDownload
- (void)dealloc {
    [url release]; [path release]; [error release];
    [row release];
    [super dealloc];
}
@end

@interface PfDownloads (Private)
- (void)buildWindow;
- (void)layoutRows;
- (void)updateRow:(PfDownload *)d;
- (void)startQueued;
- (void)save;
- (void)load;
- (void)transfer:(PfDownload *)d;
- (void)progress:(NSArray *)args;
- (void)finished:(NSArray *)args;
- (void)dropRow:(PfDownload *)d;
@end

static PfDownloads *g_shared;

@implementation PfDownloads

/* Instance state kept in statics: there is only one Downloads window. */
static NSPanel        *g_win;
static PfFlippedView  *g_list;
static NSMutableArray *g_items;      /* PfDownload, newest first */

+ (PfDownloads *)shared {
    if (!g_shared) {
        g_shared = [[PfDownloads alloc] init];
        g_items = [[NSMutableArray alloc] init];
        [g_shared buildWindow];
        [g_shared load];
    }
    return g_shared;
}

static NSString *downloads_dir(void) {
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:@"Downloads"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir attributes:nil];
    return dir;
}

static NSString *list_file(void) {
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:
                         @"Library/Application Support/PocketFox"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir attributes:nil];
    return [dir stringByAppendingPathComponent:@"downloads.plist"];
}

/* A name not in use in dir, counting our own unfinished downloads too
 * ("file.zip", "file 2.zip", "file 3.zip", ...). */
static NSString *free_path(NSString *dir, NSString *name) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *base = [name stringByDeletingPathExtension];
    NSString *ext = [name pathExtension];
    NSString *p = [dir stringByAppendingPathComponent:name];
    int n = 2;
    for (;;) {
        BOOL taken = [fm fileExistsAtPath:p] ||
                     [fm fileExistsAtPath:[p stringByAppendingString:@".part"]];
        unsigned i;
        for (i = 0; !taken && i < [g_items count]; i++)
            if ([((PfDownload *)[g_items objectAtIndex:i])->path isEqualToString:p]) taken = YES;
        if (!taken) return p;
        p = [dir stringByAppendingPathComponent:
                 [ext length] ? [NSString stringWithFormat:@"%@ %d.%@", base, n, ext]
                              : [NSString stringWithFormat:@"%@ %d", base, n]];
        n++;
    }
}

- (void)showWindow:(id)sender {
    [g_win makeKeyAndOrderFront:sender];
}

/* ---- Window ---- */

static NSTextField *label(NSRect r, float size, BOOL bold) {
    NSTextField *t = [[NSTextField alloc] initWithFrame:r];
    [t setEditable:NO];
    [t setSelectable:NO];
    [t setBezeled:NO];
    [t setDrawsBackground:NO];
    [t setFont:bold ? [NSFont boldSystemFontOfSize:size] : [NSFont systemFontOfSize:size]];
    [[t cell] setLineBreakMode:NSLineBreakByTruncatingMiddle];
    return t;
}

- (void)buildWindow {
    NSScrollView *sv;
    NSButton *clear;
    NSView *content;
    g_win = [[NSPanel alloc] initWithContentRect:NSMakeRect(120, 120, 520, 340)
                                       styleMask:(NSTitledWindowMask | NSClosableWindowMask |
                                                  NSMiniaturizableWindowMask | NSResizableWindowMask)
                                         backing:NSBackingStoreBuffered defer:YES];
    [g_win setTitle:@"Downloads"];
    [g_win setFloatingPanel:NO];
    [g_win setHidesOnDeactivate:NO];
    [g_win setReleasedWhenClosed:NO];
    [g_win setMinSize:NSMakeSize(380, 160)];
    [g_win setFrameAutosaveName:@"PocketFoxDownloads"];
    content = [g_win contentView];

    sv = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 36, 520, 304)];
    [sv setHasVerticalScroller:YES];
    [sv setBorderType:NSBezelBorder];
    [sv setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
    g_list = [[PfFlippedView alloc] initWithFrame:NSMakeRect(0, 0, [sv contentSize].width, 10)];
    [g_list setAutoresizingMask:NSViewWidthSizable];
    [sv setDocumentView:g_list];
    [content addSubview:sv];
    [sv release];

    clear = [[NSButton alloc] initWithFrame:NSMakeRect(8, 4, 120, 28)];
    [clear setTitle:@"Clear Finished"];
    [clear setBezelStyle:NSRoundedBezelStyle];
    [clear setTarget:self];
    [clear setAction:@selector(clearFinished:)];
    [content addSubview:clear];
    [clear release];
}

- (NSButton *)rowButton:(NSString *)title action:(SEL)sel item:(PfDownload *)d x:(float)x {
    NSButton *b = [[NSButton alloc] initWithFrame:NSMakeRect(x, 22, 68, 24)];
    [b setTitle:title];
    [b setBezelStyle:NSRoundedBezelStyle];
    [[b cell] setControlSize:NSSmallControlSize];
    [b setFont:[NSFont systemFontOfSize:11]];
    [b setTarget:self];
    [b setAction:sel];
    [b setAutoresizingMask:NSViewMinXMargin];
    [[b cell] setRepresentedObject:d];
    return b;
}

- (void)makeRow:(PfDownload *)d {
    float W = (float)[g_list bounds].size.width;
    NSBox *sep;
    /* flipped: the y values below count from the row's top */
    d->row = [[PfFlippedView alloc] initWithFrame:NSMakeRect(0, 0, W, ROW_H)];
    [d->row setAutoresizingMask:NSViewWidthSizable];
    d->nameLabel = label(NSMakeRect(10, 4, W - 240, 17), 12, YES);
    [d->nameLabel setAutoresizingMask:NSViewWidthSizable];
    [d->nameLabel setStringValue:[d->path lastPathComponent]];
    [d->nameLabel setToolTip:d->url];
    d->bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(10, 23, W - 240, 12)];
    [d->bar setStyle:NSProgressIndicatorBarStyle];
    [d->bar setControlSize:NSSmallControlSize];
    [d->bar setIndeterminate:NO];
    [d->bar setMinValue:0];
    [d->bar setAutoresizingMask:NSViewWidthSizable];
    d->infoLabel = label(NSMakeRect(10, 37, W - 240, 15), 10, NO);
    [d->infoLabel setAutoresizingMask:NSViewWidthSizable];
    [d->infoLabel setTextColor:[NSColor darkGrayColor]];
    d->pauseBtn = [self rowButton:@"Pause" action:@selector(pauseResume:) item:d x:W - 222];
    d->stopBtn = [self rowButton:@"Cancel" action:@selector(stopOrRemove:) item:d x:W - 150];
    d->showBtn = [self rowButton:@"Show" action:@selector(reveal:) item:d x:W - 78];
    sep = [[NSBox alloc] initWithFrame:NSMakeRect(0, ROW_H - 1, W, 1)];
    [sep setBoxType:NSBoxSeparator];
    [sep setAutoresizingMask:NSViewWidthSizable];
    [d->row addSubview:d->nameLabel]; [d->nameLabel release];
    [d->row addSubview:d->bar];       [d->bar release];
    [d->row addSubview:d->infoLabel]; [d->infoLabel release];
    [d->row addSubview:d->pauseBtn];  [d->pauseBtn release];
    [d->row addSubview:d->stopBtn];   [d->stopBtn release];
    [d->row addSubview:d->showBtn];   [d->showBtn release];
    [d->row addSubview:sep];          [sep release];
}

/* The list and each row are flipped views: rows go top-down. */
- (void)layoutRows {
    unsigned i, n = (unsigned)[g_items count];
    float W = (float)[[g_list enclosingScrollView] contentSize].width;
    float H = MAX((float)[[g_list enclosingScrollView] contentSize].height, n * ROW_H);
    [g_list setFrameSize:NSMakeSize(W, H)];
    for (i = 0; i < n; i++) {
        PfDownload *d = [g_items objectAtIndex:i];
        if (!d->row) [self makeRow:d];
        if ([d->row superview] != g_list) [g_list addSubview:d->row];
        [d->row setFrame:NSMakeRect(0, i * ROW_H, W, ROW_H)];
        [self updateRow:d];
    }
    [g_list setNeedsDisplay:YES];
}

- (void)updateRow:(PfDownload *)d {
    NSString *info;
    BOOL known = d->total > 0;
    if (!d->row) return;
    [d->bar setIndeterminate:(d->state == DL_RUNNING && !known)];
    if (d->state == DL_RUNNING && !known) [d->bar startAnimation:nil];
    else [d->bar stopAnimation:nil];
    [d->bar setMaxValue:known ? (double)d->total : 1.0];
    [d->bar setDoubleValue:known ? (double)d->got : (d->state == DL_DONE ? 1.0 : 0.0)];
    switch (d->state) {
    case DL_RUNNING:
        info = known ? [NSString stringWithFormat:@"%@ of %@", size_str(d->got), size_str(d->total)]
                     : [NSString stringWithFormat:@"%@", size_str(d->got)];
        if (d->speed > 1)
            info = [info stringByAppendingFormat:@" (%@/s)", size_str((long long)d->speed)];
        if (known && d->speed > 1)
            info = [info stringByAppendingFormat:@", %@ left",
                                                 time_str((d->total - d->got) / d->speed)];
        if (d->retries) info = [info stringByAppendingFormat:@", retry %d", d->retries];
        break;
    case DL_QUEUED: info = @"Waiting..."; break;
    case DL_PAUSED:
        info = [NSString stringWithFormat:@"Paused at %@%@", size_str(d->got),
                         known ? [NSString stringWithFormat:@" of %@", size_str(d->total)] : @""];
        if (d->error) info = [info stringByAppendingFormat:@" (%@)", d->error];
        break;
    case DL_DONE: info = [NSString stringWithFormat:@"Done, %@", size_str(d->got)]; break;
    default:
        info = [NSString stringWithFormat:@"Failed: %@", d->error ? d->error : @"unknown error"];
        break;
    }
    [d->infoLabel setStringValue:info];
    [d->pauseBtn setTitle:(d->state == DL_RUNNING || d->state == DL_QUEUED) ? @"Pause"
                          : d->state == DL_FAILED ? @"Retry" : @"Resume"];
    [d->pauseBtn setEnabled:d->state != DL_DONE];
    [d->stopBtn setTitle:(d->state == DL_DONE || d->state == DL_FAILED) ? @"Remove" : @"Cancel"];
    [d->showBtn setEnabled:d->state == DL_DONE];
}

/* ---- Starting, pausing, finishing ---- */

- (void)downloadURL:(NSString *)u headers:(const char *)headers {
    char name[256];
    PfDownload *d;
    const char *cu = [u UTF8String];
    if (!cu) return;
    if (pf_download_filename(headers, cu, name, sizeof(name)) != 0) strcpy(name, "download");
    d = [[PfDownload alloc] init];
    d->url = [u copy];
    {
        NSString *n = [NSString stringWithUTF8String:name];
        d->path = [free_path(downloads_dir(), n ? n : @"download") retain];
    }
    d->state = DL_QUEUED;
    d->total = -1;
    [g_items insertObject:d atIndex:0];
    [d release];
    [self layoutRows];
    [self startQueued];
    [self save];
    [self showWindow:nil];
}

- (void)startQueued {
    unsigned i, running = 0;
    for (i = 0; i < [g_items count]; i++)
        if (((PfDownload *)[g_items objectAtIndex:i])->state == DL_RUNNING) running++;
    /* oldest first: the list is newest first */
    for (i = (unsigned)[g_items count]; i-- > 0 && running < MAX_RUNNING; ) {
        PfDownload *d = [g_items objectAtIndex:i];
        if (d->state != DL_QUEUED) continue;
        d->state = DL_RUNNING;
        d->cancel = 0;
        d->lastT = now_s();
        d->lastGot = d->got;
        d->speed = 0;
        running++;
        [self updateRow:d];
        /* detachNewThreadSelector retains self and d (as the argument) */
        [NSThread detachNewThreadSelector:@selector(transfer:) toTarget:self withObject:d];
    }
}

static void on_progress(void *ctx, unsigned long long got, long long total) {
    PfDownload *d = (PfDownload *)ctx;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [g_shared performSelectorOnMainThread:@selector(progress:)
                               withObject:[NSArray arrayWithObjects:d,
                                              [NSNumber numberWithUnsignedLongLong:got],
                                              [NSNumber numberWithLongLong:total], nil]
                            waitUntilDone:NO];
    [pool release];
}

/* Background thread: the whole transfer. */
- (void)transfer:(PfDownload *)d {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    HttpResponse *r;
    unsigned flags = d->discard ? PF_DL_DISCARD : PF_DL_RESUME;
    NSString *err = nil;
    int ok;
    r = http_download([d->url UTF8String], [d->path fileSystemRepresentation], 10,
                      &d->cancel, flags, on_progress, d);
    ok = r && r->status_code >= 200 && r->status_code < 300 && !r->error[0];
    if (!ok)
        err = r ? (r->error[0] ? [NSString stringWithUTF8String:r->error]
                               : [NSString stringWithFormat:@"HTTP %d", r->status_code])
                : @"out of memory";
    [self performSelectorOnMainThread:@selector(finished:)
                           withObject:[NSArray arrayWithObjects:d,
                                          [NSNumber numberWithBool:ok],
                                          err ? err : @"",
                                          [NSNumber numberWithLongLong:
                                              r ? (long long)r->download_bytes : -1],
                                          [NSNumber numberWithInt:r ? r->status_code : 0], nil]
                        waitUntilDone:NO];
    http_response_free(r);
    [pool release];
}

- (void)progress:(NSArray *)args {
    PfDownload *d = [args objectAtIndex:0];
    double t = now_s();
    if (d->state != DL_RUNNING) return;
    d->got = [[args objectAtIndex:1] longLongValue];
    d->total = [[args objectAtIndex:2] longLongValue];
    if (t - d->lastT >= 0.5) {   /* smoothed speed, half-second samples */
        double inst = (d->got - d->lastGot) / (t - d->lastT);
        d->speed = d->speed > 0 ? 0.7 * d->speed + 0.3 * inst : inst;
        d->lastT = t;
        d->lastGot = d->got;
    }
    [self updateRow:d];
}

/* A dropped connection or server error, not the user's Pause. */
- (void)retryLater:(PfDownload *)d {
    if (d->state == DL_PAUSED && d->retries > 0 && d->retries <= MAX_RETRIES) {
        d->state = DL_QUEUED;
        [self updateRow:d];
        [self startQueued];
    }
}

- (void)finished:(NSArray *)args {
    PfDownload *d = [args objectAtIndex:0];
    BOOL ok = [[args objectAtIndex:1] boolValue];
    NSString *err = [args objectAtIndex:2];
    long long bytes = [[args objectAtIndex:3] longLongValue];
    int status = [[args objectAtIndex:4] intValue];
    BOOL userPaused = d->cancel != 0;
    if (![g_items containsObject:d]) {   /* Cancelled while running: drop the partial file */
        const char *p = [d->path fileSystemRepresentation];
        char tmp[1100];
        snprintf(tmp, sizeof(tmp), "%s.part", p);
        unlink(tmp);
        snprintf(tmp, sizeof(tmp), "%s.part.meta", p);
        unlink(tmp);
        [self startQueued];
        return;
    }
    d->discard = 0;
    [d->error release];
    d->error = nil;
    if (ok) {
        d->state = DL_DONE;
        d->retries = 0;
        if (bytes >= 0) d->got = bytes;
        if (d->total < 0) d->total = d->got;
    } else if (userPaused) {
        d->state = DL_PAUSED;
    } else {
        unsigned long long have = 0;
        long long tot = -1;
        BOOL partial = pf_download_partial([d->path fileSystemRepresentation], &have, &tot);
        d->error = [err copy];
        /* Server said no (4xx), or nothing to resume from: a real failure.
         * Otherwise (network trouble) resume by itself a few times,
         * waiting longer each time. */
        if ((status >= 400 && status < 500) || !partial) {
            d->state = DL_FAILED;
        } else {
            d->state = DL_PAUSED;
            d->got = (long long)have;
            if (tot > 0) d->total = tot;
            if (d->retries < MAX_RETRIES) {
                d->retries++;
                [self performSelector:@selector(retryLater:) withObject:d
                           afterDelay:3.0 * d->retries];
            }
        }
    }
    [self updateRow:d];
    [self save];
    [self startQueued];
}

/* ---- Buttons ---- */

- (void)pauseResume:(id)sender {
    PfDownload *d = [[sender cell] representedObject];
    if (d->state == DL_RUNNING) {
        d->cancel = 1;           /* the thread stops, keeping the .part file */
        [d->pauseBtn setEnabled:NO];
        [d->infoLabel setStringValue:@"Pausing..."];
    } else if (d->state == DL_QUEUED) {
        d->state = DL_PAUSED;
        [self updateRow:d];
    } else if (d->state == DL_PAUSED || d->state == DL_FAILED) {
        if (d->state == DL_FAILED) d->discard = 1;   /* Retry starts over */
        d->retries = 0;
        d->state = DL_QUEUED;
        [self updateRow:d];
        [self startQueued];
    }
    [self save];
}

- (void)stopOrRemove:(id)sender {
    PfDownload *d = [[sender cell] representedObject];
    const char *p = [d->path fileSystemRepresentation];
    [d retain];   /* until the end of this method */
    if (d->state == DL_RUNNING) {
        /* Cancel: the thread stops; finished: then deletes the partial
         * file, seeing d is no longer listed. */
        d->cancel = 1;
    } else if (d->state != DL_DONE) {   /* Cancel a paused one, Remove a failed one */
        char tmp[1100];
        snprintf(tmp, sizeof(tmp), "%s.part", p);
        unlink(tmp);
        snprintf(tmp, sizeof(tmp), "%s.part.meta", p);
        unlink(tmp);
    }
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(retryLater:) object:d];
    [self dropRow:d];
    [g_items removeObject:d];    /* a running thread still holds d */
    [d release];
    [self layoutRows];
    [self save];
}

/* Take a row off screen. Its buttons point back at d (representedObject
 * retains), so clear them, or d and its row would keep each other alive. */
- (void)dropRow:(PfDownload *)d {
    [[d->pauseBtn cell] setRepresentedObject:nil];
    [[d->stopBtn cell] setRepresentedObject:nil];
    [[d->showBtn cell] setRepresentedObject:nil];
    [d->row removeFromSuperview];
}

- (void)reveal:(id)sender {
    PfDownload *d = [[sender cell] representedObject];
    [[NSWorkspace sharedWorkspace] selectFile:d->path inFileViewerRootedAtPath:@""];
}

- (void)clearFinished:(id)sender {
    unsigned i;
    for (i = (unsigned)[g_items count]; i-- > 0; ) {
        PfDownload *d = [g_items objectAtIndex:i];
        if (d->state == DL_DONE) {
            [self dropRow:d];
            [g_items removeObjectAtIndex:i];
        }
    }
    [self layoutRows];
    [self save];
}

/* ---- Keeping the list ---- */

- (void)save {
    NSMutableArray *a = [NSMutableArray array];
    unsigned i;
    for (i = 0; i < [g_items count] && i < 100; i++) {
        PfDownload *d = [g_items objectAtIndex:i];
        BOOL active = d->state == DL_RUNNING || d->state == DL_QUEUED;
        int st = active ? DL_PAUSED : d->state;
        [a addObject:[NSDictionary dictionaryWithObjectsAndKeys:
                         [NSNumber numberWithBool:active], @"resume",
                         d->url, @"url", d->path, @"path",
                         [NSNumber numberWithInt:st], @"state",
                         [NSNumber numberWithLongLong:d->got], @"got",
                         [NSNumber numberWithLongLong:d->total], @"total",
                         d->error ? d->error : @"", @"error", nil]];
    }
    [a writeToFile:list_file() atomically:YES];
}

- (void)load {
    NSArray *a = [NSArray arrayWithContentsOfFile:list_file()];
    unsigned i;
    for (i = 0; i < [a count]; i++) {
        NSDictionary *e = [a objectAtIndex:i];
        PfDownload *d;
        NSString *u, *p;
        if (![e isKindOfClass:[NSDictionary class]]) continue;
        u = [e objectForKey:@"url"];
        p = [e objectForKey:@"path"];
        if (![u isKindOfClass:[NSString class]] || ![p isKindOfClass:[NSString class]]) continue;
        d = [[PfDownload alloc] init];
        d->url = [u copy];
        d->path = [p copy];
        d->state = [[e objectForKey:@"state"] intValue];
        d->got = [[e objectForKey:@"got"] longLongValue];
        d->total = [[e objectForKey:@"total"] longLongValue];
        if ([[e objectForKey:@"error"] length]) d->error = [[e objectForKey:@"error"] copy];
        if (d->state == DL_PAUSED) {   /* the partial file decides */
            unsigned long long have = 0;
            long long tot = -1;
            if (pf_download_partial([p fileSystemRepresentation], &have, &tot)) {
                d->got = (long long)have;
                if (tot > 0) d->total = tot;
                /* it was running when PocketFox quit: carry on by itself */
                if ([[e objectForKey:@"resume"] boolValue]) d->state = DL_QUEUED;
            } else {
                d->got = 0;
            }
        }
        if (d->state == DL_DONE && ![[NSFileManager defaultManager] fileExistsAtPath:p]) {
            [d release];   /* the user deleted or moved the file */
            continue;
        }
        [g_items addObject:d];
        [d release];
    }
    [self layoutRows];
    [self startQueued];
}

+ (void)launched {
    NSArray *a = [NSArray arrayWithContentsOfFile:list_file()];
    unsigned i;
    for (i = 0; i < [a count]; i++) {
        NSDictionary *e = [a objectAtIndex:i];
        if ([e isKindOfClass:[NSDictionary class]] && [[e objectForKey:@"resume"] boolValue]) {
            [[PfDownloads shared] showWindow:nil];   /* loads the list, resumes */
            return;
        }
    }
}

+ (void)quitting {
    if (g_shared) [g_shared saveForQuit];
}

- (void)saveForQuit {
    unsigned i;
    for (i = 0; i < [g_items count]; i++) {
        PfDownload *d = [g_items objectAtIndex:i];
        if (d->state == DL_RUNNING) d->cancel = 1;   /* .part kept; resumes next time */
    }
    [self save];
}

@end
