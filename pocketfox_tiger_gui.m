/*
 * PocketFox Browser - Web Browser for PowerPC Tiger / Leopard
 *
 * Features:
 *   - HTTPS via embedded mbedTLS (TLS 1.2)
 *   - HTTP via plain sockets
 *   - Redirect following (301/302/307)
 *   - Chunked transfer decoding
 *   - Clickable links (resolved against the page URL, RFC 3986)
 *   - Back/Forward navigation
 *   - Bookmarks
 *   - Status bar with connection info
 *   - View Source mode
 *
 * Build on Tiger:
 *   gcc -arch ppc -O2 -mcpu=7450 -framework Cocoa -DHAVE_MBEDTLS \
 *       -I./mbedtls-2.28.8/include -o PocketFox \
 *       pocketfox_tiger_gui.m pocketfox_http.c pocketfox_render.c pocketfox_ssl_tiger.c \
 *       -L./mbedtls-2.28.8/library -lmbedtls -lmbedx509 -lmbedcrypto
 */

#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pocketfox_http.h"
#include "pocketfox_render.h"

/* Forward declarations from pocketfox_ssl_tiger.c */
extern int pocketfox_ssl_init(void);
extern void pocketfox_ssl_shutdown(void);

/* ============================================
 * HTML Entity Decoder & Tag Stripper
 * ============================================ */

/* HTML rendering lives in pocketfox_render.c (pf_strip_html / pf_extract_title). */

/* ============================================
 * History Stack
 * ============================================ */

#define MAX_HISTORY 100

typedef struct {
    char urls[MAX_HISTORY][2048];
    int count;
    int current;  /* -1 = none */
} History;

static void history_init(History *h) {
    h->count = 0;
    h->current = -1;
}

static void history_push(History *h, const char *url) {
    /* If we're not at the end, truncate forward history */
    if (h->current < h->count - 1) {
        h->count = h->current + 1;
    }
    if (h->count >= MAX_HISTORY) {
        /* Shift everything down */
        memmove(h->urls[0], h->urls[1], (MAX_HISTORY - 1) * 2048);
        h->count = MAX_HISTORY - 1;
    }
    strncpy(h->urls[h->count], url, 2047);
    h->urls[h->count][2047] = '\0';
    h->current = h->count;
    h->count++;
}

static const char *history_back(History *h) {
    if (h->current > 0) {
        h->current--;
        return h->urls[h->current];
    }
    return NULL;
}

static const char *history_forward(History *h) {
    if (h->current < h->count - 1) {
        h->current++;
        return h->urls[h->current];
    }
    return NULL;
}

/* ============================================
 * Bookmarks (simple file-based)
 * ============================================ */

#define MAX_BOOKMARKS 50
#define BOOKMARKS_FILE "~/.pocketfox_bookmarks"

typedef struct {
    char urls[MAX_BOOKMARKS][2048];
    char titles[MAX_BOOKMARKS][256];
    int count;
} Bookmarks;

static char *expand_tilde(const char *path) {
    if (path[0] != '~') return strdup(path);
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    size_t len = strlen(home) + strlen(path);
    char *out = (char *)malloc(len + 1);
    snprintf(out, len + 1, "%s%s", home, path + 1);
    return out;
}

static void bookmarks_load(Bookmarks *bm) {
    memset(bm, 0, sizeof(Bookmarks));
    char *path = expand_tilde(BOOKMARKS_FILE);
    FILE *f = fopen(path, "r");
    free(path);
    if (!f) return;

    char line[2304];
    while (fgets(line, sizeof(line), f) && bm->count < MAX_BOOKMARKS) {
        /* Format: URL<tab>Title */
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        char *tab = strchr(line, '\t');
        if (tab) {
            *tab = '\0';
            strncpy(bm->urls[bm->count], line, 2047);
            strncpy(bm->titles[bm->count], tab + 1, 255);
        } else {
            strncpy(bm->urls[bm->count], line, 2047);
            strncpy(bm->titles[bm->count], line, 255);
        }
        bm->count++;
    }
    fclose(f);
}

static void bookmarks_save(Bookmarks *bm) {
    char *path = expand_tilde(BOOKMARKS_FILE);
    FILE *f = fopen(path, "w");
    free(path);
    if (!f) return;
    int i;
    for (i = 0; i < bm->count; i++) {
        fprintf(f, "%s\t%s\n", bm->urls[i], bm->titles[i]);
    }
    fclose(f);
}

static void bookmarks_add(Bookmarks *bm, const char *url, const char *title) {
    if (bm->count >= MAX_BOOKMARKS) return;
    strncpy(bm->urls[bm->count], url, 2047);
    strncpy(bm->titles[bm->count], title[0] ? title : url, 255);
    bm->count++;
    bookmarks_save(bm);
}

/* ============================================
 * Application Controller
 * ============================================ */

@interface PocketFoxApp : NSObject {
    NSWindow     *window;
    NSTextField  *urlField;
    NSTextView   *contentView;
    NSTextField  *statusBar;
    NSButton     *backBtn;
    NSButton     *fwdBtn;
    NSButton     *goBtn;
    NSButton     *bookmarkBtn;
    NSPopUpButton *bookmarkMenu;
    History       history;
    Bookmarks     bookmarks;
    char          pageTitle[256];
    int           viewSource;
    int           readerMode;   /* show only <main>/<article> when the page has one */
}
- (void)createUI;
- (void)navigateTo:(NSString *)url pushHistory:(BOOL)push;
- (void)goAction:(id)sender;
- (void)openStartURL:(NSString *)url;
- (void)backAction:(id)sender;
- (void)forwardAction:(id)sender;
- (void)addBookmarkAction:(id)sender;
- (void)bookmarkSelected:(id)sender;
- (void)viewSourceAction:(id)sender;
- (void)readerModeAction:(id)sender;
- (void)rebuildBookmarkMenu;
- (void)updateNavButtons;
- (void)setStatus:(NSString *)text;
- (int)showRenderedHTML:(const char *)body length:(size_t)len baseURL:(const char *)base;
- (BOOL)textView:(NSTextView *)tv clickedOnLink:(id)link atIndex:(unsigned)charIndex;
@end

@implementation PocketFoxApp

- (void)createUI {
    history_init(&history);
    bookmarks_load(&bookmarks);
    pageTitle[0] = '\0';
    viewSource = 0;
    readerMode = 1;

    /* Create window */
    window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(50, 50, 860, 650)
        styleMask:(NSTitledWindowMask | NSClosableWindowMask |
                   NSMiniaturizableWindowMask | NSResizableWindowMask)
        backing:NSBackingStoreBuffered
        defer:NO];

    [window setTitle:@"PocketFox"];
    [window setMinSize:NSMakeSize(500, 400)];

    NSView *content = [window contentView];

    /* ---- Toolbar row ---- */
    int y = 616;

    /* Back button */
    backBtn = [[NSButton alloc] initWithFrame:NSMakeRect(10, y, 30, 28)];
    [backBtn setTitle:@"<"];
    [backBtn setTarget:self];
    [backBtn setAction:@selector(backAction:)];
    [backBtn setBezelStyle:NSRoundedBezelStyle];
    [backBtn setEnabled:NO];
    [content addSubview:backBtn];

    /* Forward button */
    fwdBtn = [[NSButton alloc] initWithFrame:NSMakeRect(44, y, 30, 28)];
    [fwdBtn setTitle:@">"];
    [fwdBtn setTarget:self];
    [fwdBtn setAction:@selector(forwardAction:)];
    [fwdBtn setBezelStyle:NSRoundedBezelStyle];
    [fwdBtn setEnabled:NO];
    [content addSubview:fwdBtn];

    /* URL bar */
    urlField = [[NSTextField alloc] initWithFrame:NSMakeRect(82, y + 2, 600, 24)];
    [urlField setStringValue:@"https://example.com"];
    [urlField setTarget:self];
    [urlField setAction:@selector(goAction:)];
    [urlField setFont:[NSFont systemFontOfSize:13]];
    [urlField setAutoresizingMask:NSViewWidthSizable];
    [content addSubview:urlField];

    /* Go button */
    goBtn = [[NSButton alloc] initWithFrame:NSMakeRect(690, y, 50, 28)];
    [goBtn setTitle:@"Go"];
    [goBtn setTarget:self];
    [goBtn setAction:@selector(goAction:)];
    [goBtn setBezelStyle:NSRoundedBezelStyle];
    [goBtn setAutoresizingMask:NSViewMinXMargin];
    [content addSubview:goBtn];

    /* Bookmark add button */
    bookmarkBtn = [[NSButton alloc] initWithFrame:NSMakeRect(746, y, 24, 28)];
    [bookmarkBtn setTitle:@"+"];
    [bookmarkBtn setTarget:self];
    [bookmarkBtn setAction:@selector(addBookmarkAction:)];
    [bookmarkBtn setBezelStyle:NSRoundedBezelStyle];
    [bookmarkBtn setAutoresizingMask:NSViewMinXMargin];
    [content addSubview:bookmarkBtn];

    /* Bookmarks dropdown */
    bookmarkMenu = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(774, y, 76, 28) pullsDown:YES];
    [[bookmarkMenu cell] setArrowPosition:NSPopUpArrowAtBottom];
    [bookmarkMenu setTitle:@"Bookmarks"];
    [bookmarkMenu setTarget:self];
    [bookmarkMenu setAction:@selector(bookmarkSelected:)];
    [bookmarkMenu setAutoresizingMask:NSViewMinXMargin];
    [self rebuildBookmarkMenu];
    [content addSubview:bookmarkMenu];

    /* ---- Content area ---- */
    NSScrollView *scrollView = [[NSScrollView alloc]
        initWithFrame:NSMakeRect(10, 26, 840, 585)];
    [scrollView setHasVerticalScroller:YES];
    [scrollView setHasHorizontalScroller:NO];
    [scrollView setAutohidesScrollers:NO];
    [scrollView setBorderType:NSBezelBorder];
    [scrollView setAutoresizingMask:(NSViewWidthSizable | NSViewHeightSizable)];

    NSSize sz = [scrollView contentSize];
    contentView = [[NSTextView alloc]
        initWithFrame:NSMakeRect(0, 0, sz.width, sz.height)];
    [contentView setEditable:NO];
    [contentView setDelegate:self];   /* textView:clickedOnLink:atIndex: */
    [contentView setFont:[NSFont fontWithName:@"Monaco" size:11]];
    [contentView setMinSize:NSMakeSize(0, sz.height)];
    [contentView setMaxSize:NSMakeSize(FLT_MAX, FLT_MAX)];
    [contentView setVerticallyResizable:YES];
    [contentView setHorizontallyResizable:NO];
    [contentView setAutoresizingMask:NSViewWidthSizable];
    [[contentView textContainer] setContainerSize:NSMakeSize(sz.width, FLT_MAX)];
    [[contentView textContainer] setWidthTracksTextView:YES];

    [scrollView setDocumentView:contentView];
    [content addSubview:scrollView];

    /* ---- Status bar ---- */
    statusBar = [[NSTextField alloc] initWithFrame:NSMakeRect(10, 2, 840, 20)];
    [statusBar setEditable:NO];
    [statusBar setBezeled:NO];
    [statusBar setDrawsBackground:NO];
    [statusBar setFont:[NSFont systemFontOfSize:10]];
    [statusBar setTextColor:[NSColor grayColor]];
    [statusBar setStringValue:@"Ready"];
    [statusBar setAutoresizingMask:NSViewWidthSizable];
    [content addSubview:statusBar];

    /* Welcome message */
    [contentView setString:
        @"   ____            _        _   _____          \n"
        @"  |  _ \\ ___   ___| | _____| |_|  ___|____  __\n"
        @"  | |_) / _ \\ / __| |/ / _ \\ __| |_ / _ \\ \\/ /\n"
        @"  |  __/ (_) | (__|   <  __/ |_|  _| (_) >  < \n"
        @"  |_|   \\___/ \\___|_|\\_\\___|\\__|_|  \\___/_/\\_\\\n"
        @"\n"
        @"  Modern HTTPS on PowerPC Mac OS X Tiger\n"
        @"  Version 2.0 — TLS 1.2 via mbedTLS 2.28\n\n"
        @"  Enter a URL and press Go (or Return).\n\n"
        @"  Features:\n"
        @"    - TLS 1.2 (HTTPS) and plain HTTP\n"
        @"    - Redirect following (301/302/307)\n"
        @"    - Chunked transfer decoding\n"
        @"    - Clickable links\n"
        @"    - Back/Forward navigation\n"
        @"    - Bookmarks\n"
        @"    - View Source (Cmd+U)\n\n"
        @"  Try:  example.com  |  info.cern.ch  |  wttr.in/Paris\n\n"
        @"  github.com/Scottcjn/pocketfox\n"];

    [window makeKeyAndOrderFront:nil];
}

- (void)rebuildBookmarkMenu {
    [bookmarkMenu removeAllItems];
    [bookmarkMenu addItemWithTitle:@"Bookmarks"];

    if (bookmarks.count == 0) {
        [bookmarkMenu addItemWithTitle:@"(no bookmarks)"];
        [[bookmarkMenu lastItem] setEnabled:NO];
    } else {
        int i;
        for (i = 0; i < bookmarks.count; i++) {
            NSString *title = [NSString stringWithUTF8String:bookmarks.titles[i]];
            if (!title) title = [NSString stringWithCString:bookmarks.titles[i]
                                                   encoding:NSISOLatin1StringEncoding];
            [bookmarkMenu addItemWithTitle:title];
            [[bookmarkMenu lastItem] setTag:i];
        }
    }
}

- (void)updateNavButtons {
    [backBtn setEnabled:(history.current > 0)];
    [fwdBtn setEnabled:(history.current < history.count - 1)];
}

- (void)setStatus:(NSString *)text {
    [statusBar setStringValue:text];
    [statusBar display];
}

- (void)navigateTo:(NSString *)urlString pushHistory:(BOOL)push {
    /* Add scheme if missing */
    if (![urlString hasPrefix:@"http://"] && ![urlString hasPrefix:@"https://"]) {
        urlString = [@"https://" stringByAppendingString:urlString];
    }

    [urlField setStringValue:urlString];
    [self setStatus:[NSString stringWithFormat:@"Connecting to %@...", urlString]];
    [contentView setString:@"Loading..."];
    [[contentView window] display];

    const char *url = [urlString UTF8String];

    /* Fetch with up to 10 redirects */
    HttpResponse *resp = http_fetch(url, 10);

    if (!resp || resp->status_code < 0) {
        NSString *err = resp ? [NSString stringWithFormat:@"Error: %s",
                                resp->error] : @"Error: NULL response";
        [contentView setString:err];
        [self setStatus:@"Failed"];
        if (resp) http_response_free(resp);
        return;
    }

    /* Update URL bar with final URL (after redirects) */
    NSString *finalUrl = [NSString stringWithUTF8String:resp->final_url];
    if (finalUrl) [urlField setStringValue:finalUrl];

    /* Extract title */
    pf_extract_title(resp->body, resp->body_len, pageTitle, sizeof(pageTitle));

    /* Update window title */
    if (pageTitle[0]) {
        NSString *wtitle = [NSString stringWithUTF8String:pageTitle];
        if (wtitle)
            [window setTitle:[NSString stringWithFormat:@"%@ - PocketFox", wtitle]];
    } else {
        [window setTitle:@"PocketFox"];
    }

    /* Display content */
    int nlinks = 0;
    if (viewSource) {
        NSString *displayText = [NSString stringWithUTF8String:resp->body];
        if (!displayText)
            displayText = [NSString stringWithCString:resp->body
                                             encoding:NSISOLatin1StringEncoding];
        if (!displayText) displayText = @"(Could not decode response)";
        [contentView setString:displayText];
    } else {
        nlinks = [self showRenderedHTML:resp->body length:resp->body_len
                                baseURL:resp->final_url];
    }
    [contentView scrollRangeToVisible:NSMakeRange(0, 0)];

    /* Status bar */
    NSString *status = [NSString stringWithFormat:@"HTTP %d | %s | %lu bytes",
                        resp->status_code,
                        resp->content_type[0] ? resp->content_type : "unknown",
                        (unsigned long)resp->body_len];
    if (resp->redirect_count > 0)
        status = [status stringByAppendingFormat:@" | %d redirect(s)", resp->redirect_count];
    if (nlinks > 0)
        status = [status stringByAppendingFormat:@" | %d links", nlinks];
    [self setStatus:status];

    /* Push to history */
    if (push) {
        history_push(&history, resp->final_url);
        [self updateNavButtons];
    }

    http_response_free(resp);
}

/* Render HTML into the content view with clickable links. Returns the number
 * of links made clickable (http/https targets only). */
/* Font for a styled run. Headings and bold use the system font's bold face;
 * italic is done with NSObliquenessAttributeName by the caller because
 * Lucida Grande, the Tiger/Leopard system font, has no italic face. */
static NSFont *font_for_style(unsigned style) {
    unsigned h = PF_HEADING_LEVEL(style);
    if (h) {
        static const float sizes[7] = { 0, 20, 17, 15, 13, 12, 12 };
        return [NSFont boldSystemFontOfSize:sizes[h]];
    }
    if (style & PF_MONO) {
        NSFont *m = [NSFont fontWithName:@"Monaco" size:11];
        if (m && (style & PF_BOLD))
            m = [[NSFontManager sharedFontManager] convertFont:m toHaveTrait:NSBoldFontMask];
        return m;
    }
    if (style & PF_BOLD) return [NSFont boldSystemFontOfSize:12];
    return nil;
}

- (int)showRenderedHTML:(const char *)body length:(size_t)len baseURL:(const char *)base {
    PfPage *page = pf_render_page_opts(body, len, readerMode ? PF_OPT_READER : 0);
    NSString *text;
    BOOL utf8 = YES;
    NSMutableAttributedString *as;
    NSDictionary *baseAttrs;
    int linked = 0;

    if (!page) {
        [contentView setString:@"(Out of memory while rendering the page)"];
        return 0;
    }
    text = [NSString stringWithUTF8String:page->text];
    if (!text) {
        /* Not valid UTF-8: show the bytes as Latin-1, one byte per character,
         * so link positions are plain byte offsets. */
        text = [NSString stringWithCString:page->text encoding:NSISOLatin1StringEncoding];
        utf8 = NO;
    }
    if (!text) {
        pf_page_free(page);
        [contentView setString:@"(Could not decode response)"];
        return 0;
    }

    baseAttrs = [NSDictionary dictionaryWithObject:[NSFont systemFontOfSize:12]
                                            forKey:NSFontAttributeName];
    as = [[NSMutableAttributedString alloc] initWithString:text attributes:baseAttrs];

    /* Styled runs. Inner elements close first, so an enclosing heading's
     * span comes later in the array and its font wins where they overlap. */
    if (page->nspans > 0) {
        size_t n = page->nspans, k;
        size_t *off = (size_t *)malloc(2 * n * sizeof(size_t));
        unsigned long *u = (unsigned long *)malloc(2 * n * sizeof(unsigned long));
        if (off && u) {
            unsigned long textLen = (unsigned long)[text length];
            for (k = 0; k < n; k++) {
                off[2 * k] = page->spans[k].start;
                off[2 * k + 1] = page->spans[k].end;
            }
            if (!utf8) {
                for (k = 0; k < 2 * n; k++) u[k] = (unsigned long)off[k];
            } else if (pf_utf16_offsets(page, off, u, 2 * n) != 0) {
                n = 0;
            }
            for (k = 0; k < n; k++) {
                unsigned long st = u[2 * k], en = u[2 * k + 1];
                unsigned style = page->spans[k].style;
                NSFont *f;
                if (en <= st || en > textLen) continue;
                f = font_for_style(style);
                if (f) [as addAttribute:NSFontAttributeName value:f range:NSMakeRange(st, en - st)];
                if (style & PF_ITALIC)
                    [as addAttribute:NSObliquenessAttributeName
                               value:[NSNumber numberWithFloat:0.2f]
                               range:NSMakeRange(st, en - st)];
            }
        }
        free(off);
        free(u);
    }

    if (page->nlinks > 0) {
        unsigned long *st = (unsigned long *)malloc(page->nlinks * sizeof(unsigned long));
        unsigned long *ln = (unsigned long *)malloc(page->nlinks * sizeof(unsigned long));
        if (st && ln) {
            size_t k;
            unsigned long textLen = (unsigned long)[text length];
            if (utf8) {
                pf_page_utf16_ranges(page, st, ln);
            } else {
                for (k = 0; k < page->nlinks; k++) {
                    st[k] = (unsigned long)page->links[k].start;
                    ln[k] = (unsigned long)(page->links[k].end - page->links[k].start);
                }
            }
            for (k = 0; k < page->nlinks; k++) {
                char absurl[2048];
                NSString *target;
                if (ln[k] == 0 || st[k] + ln[k] > textLen) continue;
                if (pf_resolve_url(base, page->links[k].href, absurl, sizeof(absurl)) != PF_URL_OK)
                    continue;   /* #fragment, mailto:, javascript: ... stay plain text */
                target = [NSString stringWithUTF8String:absurl];
                if (!target) continue;
                [as addAttributes:[NSDictionary dictionaryWithObjectsAndKeys:
                                      target, NSLinkAttributeName,
                                      [NSColor blueColor], NSForegroundColorAttributeName,
                                      [NSNumber numberWithInt:1], NSUnderlineStyleAttributeName,
                                      nil]
                            range:NSMakeRange(st[k], ln[k])];
                linked++;
            }
        }
        free(st);
        free(ln);
    }

    [[contentView textStorage] setAttributedString:as];
    [as release];
    pf_page_free(page);
    return linked;
}

/* NSTextView delegate: a link was clicked. The link value is the absolute URL
 * string set in showRenderedHTML (an NSURL is accepted too). */
- (BOOL)textView:(NSTextView *)tv clickedOnLink:(id)link atIndex:(unsigned)charIndex {
    NSString *url = [link isKindOfClass:[NSURL class]] ? [(NSURL *)link absoluteString]
                                                       : [link description];
    if (!url || [url length] == 0) return NO;
    viewSource = 0;
    [self navigateTo:url pushHistory:YES];
    return YES;
}

- (void)goAction:(id)sender {
    NSString *urlString = [urlField stringValue];
    if ([urlString length] == 0) return;
    viewSource = 0;
    [self navigateTo:urlString pushHistory:YES];
}

/* Load a URL given on the command line once the run loop has started. */
- (void)openStartURL:(NSString *)url {
    if (url == nil || [url length] == 0) return;
    [urlField setStringValue:url];
    [self performSelector:@selector(goAction:) withObject:nil afterDelay:0.0];
}

- (void)backAction:(id)sender {
    const char *url = history_back(&history);
    if (url) {
        [self navigateTo:[NSString stringWithUTF8String:url] pushHistory:NO];
        [self updateNavButtons];
    }
}

- (void)forwardAction:(id)sender {
    const char *url = history_forward(&history);
    if (url) {
        [self navigateTo:[NSString stringWithUTF8String:url] pushHistory:NO];
        [self updateNavButtons];
    }
}

- (void)addBookmarkAction:(id)sender {
    const char *url = [[urlField stringValue] UTF8String];
    if (url && strlen(url) > 0) {
        bookmarks_add(&bookmarks, url, pageTitle);
        [self rebuildBookmarkMenu];
        [self setStatus:@"Bookmark added"];
    }
}

- (void)bookmarkSelected:(id)sender {
    int idx = (int)[[bookmarkMenu selectedItem] tag];
    if (idx >= 0 && idx < bookmarks.count) {
        NSString *url = [NSString stringWithUTF8String:bookmarks.urls[idx]];
        viewSource = 0;
        [self navigateTo:url pushHistory:YES];
    }
}

- (void)viewSourceAction:(id)sender {
    viewSource = !viewSource;
    /* Reload current page in source mode */
    NSString *url = [urlField stringValue];
    if ([url length] > 0) {
        [self navigateTo:url pushHistory:NO];
    }
}

- (void)readerModeAction:(id)sender {
    readerMode = !readerMode;
    if ([sender respondsToSelector:@selector(setState:)])
        [sender setState:readerMode ? NSOnState : NSOffState];
    if (!viewSource && [[urlField stringValue] length] > 0)
        [self navigateTo:[urlField stringValue] pushHistory:NO];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    return YES;
}

@end

/* ============================================
 * Main
 * ============================================ */

int main(int argc, char *argv[]) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];

    pocketfox_ssl_init();

    [NSApplication sharedApplication];

    PocketFoxApp *app = [[PocketFoxApp alloc] init];
    [NSApp setDelegate:app];

    /* ---- Menu bar ---- */
    NSMenu *mainMenu = [[NSMenu alloc] init];

    /* App menu */
    NSMenuItem *appMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:appMenuItem];
    NSMenu *appMenu = [[NSMenu alloc] initWithTitle:@"PocketFox"];
    [appMenu addItemWithTitle:@"About PocketFox" action:nil keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:@"Quit PocketFox"
                       action:@selector(terminate:)
                keyEquivalent:@"q"];
    [appMenuItem setSubmenu:appMenu];

    /* View menu */
    NSMenuItem *viewMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:viewMenuItem];
    NSMenu *viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
    NSMenuItem *srcItem = [[NSMenuItem alloc]
        initWithTitle:@"View Source"
               action:@selector(viewSourceAction:)
        keyEquivalent:@"u"];
    [srcItem setTarget:app];
    [viewMenu addItem:srcItem];
    NSMenuItem *readerItem = [[NSMenuItem alloc]
        initWithTitle:@"Reader Mode"
               action:@selector(readerModeAction:)
        keyEquivalent:@"r"];
    [readerItem setTarget:app];
    [readerItem setState:NSOnState];
    [viewMenu addItem:readerItem];
    [viewMenuItem setSubmenu:viewMenu];

    /* Navigate menu */
    NSMenuItem *navMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:navMenuItem];
    NSMenu *navMenu = [[NSMenu alloc] initWithTitle:@"Navigate"];

    NSMenuItem *backItem = [[NSMenuItem alloc]
        initWithTitle:@"Back" action:@selector(backAction:) keyEquivalent:@"["];
    [backItem setTarget:app];
    [navMenu addItem:backItem];

    NSMenuItem *fwdItem = [[NSMenuItem alloc]
        initWithTitle:@"Forward" action:@selector(forwardAction:) keyEquivalent:@"]"];
    [fwdItem setTarget:app];
    [navMenu addItem:fwdItem];

    [navMenuItem setSubmenu:navMenu];

    [NSApp setMainMenu:mainMenu];

    /* Create UI */
    [app createUI];

    /* Optional start page: PocketFox.app/Contents/MacOS/PocketFox URL.
     * Arguments starting with "-" are skipped (Finder passes -psn_0_NNN). */
    {
        int i;
        for (i = 1; i < argc; i++) {
            if (argv[i][0] != '-') {
                [app openStartURL:[NSString stringWithUTF8String:argv[i]]];
                break;
            }
        }
    }

    /* Run */
    [NSApp run];

    pocketfox_ssl_shutdown();
    [pool release];

    return 0;
}
