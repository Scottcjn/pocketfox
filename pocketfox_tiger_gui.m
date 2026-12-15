/*
 * PocketFox Browser - Web Browser for PowerPC Tiger / Leopard
 *
 * Features:
 *   - HTTPS via mbedTLS 4.1 LTS (TLS 1.3 and 1.2), sessions resumed
 *   - HTTP via plain sockets, keep-alive, gzip/deflate
 *   - Pages load on a background thread; Stop (Cmd-.) works mid-load
 *   - Reader mode, styled text, clickable links (RFC 3986 resolution)
 *   - Back/Forward from a compressed in-memory page cache
 *   - Bookmarks, View Source, status bar showing what each page cost
 *
 * Build: ./build_mbedtls_tiger.sh && ./build_browser.sh
 */

#import <Cocoa/Cocoa.h>
#include <ApplicationServices/ApplicationServices.h>  /* ImageIO (10.4+) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "pocketfox_http.h"
#include "pocketfox_render.h"
#include "pocketfox_cache.h"
#include "pocketfox_cookies.h"
#include "pocketfox_history.h"
#import "pocketfox_skin.h"
#import "pocketfox_downloads.h"
#import "pocketfox_layout.h"
#include "pocketfox_detect.h"
#include "pocketfox_dom.h"
#include "pocketfox_js.h"      /* PF_JS_CONSOLE_* levels */
#include "pocketfox_jsdom.h"
#include <pthread.h>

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

/* Write to a temporary file, then rename over the old one: a crash or a
 * full disk mid-write leaves the previous bookmarks intact. */
static int bookmarks_save(Bookmarks *bm) {
    char *path = expand_tilde(BOOKMARKS_FILE);
    char tmp[1100];
    FILE *f;
    int i, ok;
    if (!path) return -1;
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (!f) { free(path); return -1; }
    for (i = 0; i < bm->count; i++)
        fprintf(f, "%s\t%s\n", bm->urls[i], bm->titles[i]);
    ok = !ferror(f);
    if (fclose(f) != 0) ok = 0;
    if (ok && rename(tmp, path) == 0) { free(path); return 0; }
    unlink(tmp);
    free(path);
    return -1;
}

static int bookmarks_find(const Bookmarks *bm, const char *url) {
    int i;
    for (i = 0; i < bm->count; i++)
        if (strcmp(bm->urls[i], url) == 0) return i;
    return -1;
}

/* Copy src into dst (size n) with tabs and line breaks turned into spaces:
 * the file is one "URL<tab>Title" per line. */
static void field_copy(char *dst, const char *src, size_t n) {
    size_t i;
    for (i = 0; i + 1 < n && src[i]; i++)
        dst[i] = (src[i] == '\t' || src[i] == '\n' || src[i] == '\r') ? ' ' : src[i];
    dst[i] = '\0';
}

/* 1 added, 0 already there, -1 full or URL unusable. */
static int bookmarks_add(Bookmarks *bm, const char *url, const char *title) {
    if (!url[0] || strlen(url) >= sizeof(bm->urls[0]) || strpbrk(url, "\t\r\n")) return -1;
    if (bookmarks_find(bm, url) >= 0) return 0;
    if (bm->count >= MAX_BOOKMARKS) return -1;
    field_copy(bm->urls[bm->count], url, sizeof(bm->urls[0]));
    field_copy(bm->titles[bm->count], title[0] ? title : url, sizeof(bm->titles[0]));
    bm->count++;
    bookmarks_save(bm);
    return 1;
}

static int bookmarks_remove(Bookmarks *bm, const char *url) {
    int i = bookmarks_find(bm, url);
    if (i < 0) return 0;
    memmove(bm->urls[i], bm->urls[i + 1], (size_t)(bm->count - i - 1) * sizeof(bm->urls[0]));
    memmove(bm->titles[i], bm->titles[i + 1], (size_t)(bm->count - i - 1) * sizeof(bm->titles[0]));
    bm->count--;
    memset(bm->urls[bm->count], 0, sizeof(bm->urls[0]));
    memset(bm->titles[bm->count], 0, sizeof(bm->titles[0]));
    bookmarks_save(bm);
    return 1;
}

/* ============================================
 * Application Controller
 * ============================================ */

/* Text size: every page font is a base size times this (View menu,
 * Cmd-= / Cmd-- / Cmd-0; remembered between runs). */
static float g_zoom = 1.0f;
#define ZOOM(pt) ((float)(pt) * g_zoom)

/* Look: 0 = plain Aqua, 1 = Classic (a 90s browser toolbar, grey pages,
 * Times text, purple visited links) inside the Aqua window. View menu,
 * remembered between runs. */
static int g_skin = 1;
#define RETRO (g_skin == 1)

/* A font by name, else the system font: a missing font must not leave
 * the page without one. */
static NSFont *named_font(NSString *name, float size, BOOL bold) {
    NSFont *f = [NSFont fontWithName:name size:size];
    if (!f) return bold ? [NSFont boldSystemFontOfSize:size] : [NSFont systemFontOfSize:size];
    return f;
}

/* One page load running on a background thread. The thread owns nothing
 * here after it hands the job back; the main thread frees it. */
typedef struct {
    char          url[2048];
    volatile int  cancel;       /* set by Stop or by a newer navigation */
    int           gen;          /* loadGen when started */
    BOOL          push;
    BOOL          lite;         /* url is a text-only edition we switched to */
    double        started;
    char         *post;         /* malloc'd form body for a POST, else NULL */
    size_t        post_len;
    HttpResponse *resp;
} PfLoad;

/* ---- JavaScript: one scripted page per window ----
 *
 * A page is first drawn from its HTML as before. If it has scripts, a
 * background thread parses it into a document, runs the scripts
 * (pocketfox_jsdom) and hands the page to the main thread, which from then
 * on owns it: timers (one NSTimer), XMLHttpRequest/fetch results, clicks,
 * and a redraw from the document whenever scripts change it. */
#define PF_HREF_JS "pocketfox-js:"    /* + index into PfScript.links */

@class PfBrowser;
typedef struct PfScript {
    PfBrowser    *b;            /* not retained: the browser owns this */
    int           serial;       /* the browser's jsSerial for this page */
    volatile int  cancel;       /* page gone: script fetches give up */
    int           onMain;       /* the main thread owns the page now */
    int           inCall;       /* inside a pf_jsdom_* call (main thread) */
    int           dead;         /* torn down during a call: free after it */
    PfDoc        *doc;
    PfJsPage     *page;
    char         *html;         /* loader thread input, freed by the thread */
    size_t        html_len;
    char          base[2048];
    char          charset[48];
    int           vw, vh;       /* viewport for window.innerWidth/Height */
    int           ran;          /* scripts run by pf_jsdom_run_scripts */
    unsigned long errors;       /* uncaught script errors */
    int           dialogs;      /* alert/confirm/prompt shown (capped) */
    char         *prompt;       /* prompt() answer, kept until the next one */
    char         *navURL;       /* location.href = ...: acted on after the call */
    int           navReplace;
    int           histDelta;    /* history.back()/forward() */
    PfNode       *subForm;      /* a form a script submitted (sent after the call) ... */
    PfNode       *subButton;    /* ... and its submitter, or NULL. Removed nodes
                                   stay valid until pf_jsdom_reclaim (jsRenderNow) */
    PfNode      **fnodes;       /* the drawn page's forms and controls, by key */
    size_t        nfnodes;
    int           keyedSeq;     /* renderSeq of the drawing whose forms carry these keys */
    int           dirty;        /* the document changed: draw it again */
    PfNode      **links;        /* the drawn page's <a href> elements ... */
    char        **hrefs;        /* ... and their real href values */
    size_t        nlinks;
    NSMutableArray *early;      /* network results that came before onMain */
} PfScript;

static char *js_keyed_html(PfNode *root, PfNode ***nodes_out, size_t *n_out, size_t *len_out);

/* One XMLHttpRequest / fetch() on its own thread. */
typedef struct {
    int           serial, id;
    volatile int  cancel;
    int           post;         /* else GET */
    int           same_origin;
    char          url[2048];
    char          origin[300];
    char          ctype[256];
    char         *body;
    size_t        body_len;
    HttpResponse *resp;
} PfNetJob;

/* ~/Library/Application Support/PocketFox/<name> (folder made if needed). */
static NSString *support_file(NSString *name) {
    NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:
                         @"Library/Application Support/PocketFox"];
    [[NSFileManager defaultManager] createDirectoryAtPath:dir attributes:nil];
    return [dir stringByAppendingPathComponent:name];
}

static NSString *cookie_file(void) { return support_file(@"cookies.txt"); }
static NSString *history_file(void) { return support_file(@"history.txt"); }

/* Shared by every window. */
static Bookmarks       g_bookmarks;
static int             g_readerMode = 1;   /* show only <main>/<article> when the page has one */
static int             g_preferLite = 1;   /* rewrite CNN/NPR to their text editions */
static int             g_layout = 1;       /* classic layout (tables, images, colors) for pages
                                              Reader Mode leaves alone */
/* View > Page Style: 0 Automatic (detect each page), 1 Classic, 2 Modern */
static int             g_pageStyle = 0;
static int             g_runJS = 1;        /* View > Run JavaScript */
static NSMutableArray *g_browsers;         /* every open browser window's controller */

/* One browser window: its page, its Back/Forward list, its loads. */
@interface PfBrowser : NSObject {
    NSWindow     *window;
    NSTextField  *urlField;
    NSTextView   *contentView;
    NSTextField  *statusBar;
    NSButton     *backBtn;
    NSButton     *fwdBtn;
    NSButton     *goBtn;
    NSButton     *bookmarkBtn;
    NSPopUpButton *bookmarkMenu;
    NSButton     *reloadBtn;    /* Classic skin toolbar */
    NSButton     *stopBtn;
    NSButton     *homeBtn;
    NSButton     *logoBtn;      /* Elyan Labs logo; opens elyanlabs.ai */
    NSTextField  *locLabel;     /* "Location:" */
    PfThrobber   *throbber;
    NSScrollView *scrollView;   /* owned by the window's view tree */
    BOOL          skipCache;
    unsigned      typedLen;     /* URL bar: length last typed, to tell typing from deleting */    /* Reload: fetch again even for Back/Forward-style loads */
    History       history;
    char          pageTitle[256];
    int           viewSource;
    PfLoad       *currentLoad;  /* the load in progress, or NULL */
    PfPage       *formPage;     /* the shown page, kept while it has forms (else NULL) */
    NSMutableArray *formControls; /* the open form panel's controls, by field (NSNull if none) */
    char          pageURL[2048];
    int           loadGen;      /* bumped per navigation; stale results are dropped */
    NSString     *lastStyle;    /* how the shown page was drawn: "Classic layout"... */
    int           lastDetStyle; /* PF_STYLE_* the shown page was detected as */
    unsigned      lastScripts;  /* <script> elements in it */
    int           renderSeq;    /* bumped per drawing: image results for an older one are dropped */
    NSMutableDictionary *imgCache; /* this page's decoded layout images, for redraws */
    PfScript     *js;           /* the shown page's scripts, or NULL */
    int           jsSerial;     /* bumped per scripted page; older results are dropped */
    NSTimer      *jsTimer;
    NSMutableArray *netJobs;    /* NSValue(PfNetJob *) in flight */
    BOOL          jsRender;     /* showRenderedHTML is drawing the scripted document */
    BOOL          modalForm;    /* a form panel or search prompt is up: hold script work */
    BOOL          renderPending;
    double        lastJsRender;
}
+ (PfBrowser *)openWindowWithURL:(NSString *)url;
+ (void)refreshAllBookmarkMenus;
+ (void)rerenderAll;
+ (void)reskinAll;
+ (void)saveSession;
+ (BOOL)restoreSession;
- (NSWindow *)window;
- (void)applySkin;
- (void)showWelcome;
- (void)reloadAction:(id)sender;
- (void)homeAction:(id)sender;
- (void)logoAction:(id)sender;
- (void)createUI;
- (void)navigateTo:(NSString *)url pushHistory:(BOOL)push;
- (void)navigateTo:(NSString *)url pushHistory:(BOOL)push post:(NSData *)post;
- (void)goAction:(id)sender;
- (void)openStartURL:(NSString *)url;
- (void)backAction:(id)sender;
- (void)forwardAction:(id)sender;
- (void)addBookmarkAction:(id)sender;
- (void)removeBookmarkAction:(id)sender;
- (void)rerender;
- (void)bookmarkSelected:(id)sender;
- (void)viewSourceAction:(id)sender;
- (void)openLocationAction:(id)sender;
- (void)submitForm:(int)idx;
- (void)runFormPanel:(const PfForm *)f;
- (void)sendForm:(const PfForm *)f submit:(int)submitIndex;
- (BOOL)sendForm:(const PfForm *)f values:(const char *const *)values checked:(const int *)checked
          submit:(int)submitIndex;
- (BOOL)jsOwnsForm:(const PfForm *)f;
- (void)jsSubmitForm:(const PfForm *)f values:(const char *const *)values
             checked:(const int *)checked submit:(int)submitIndex;
- (BOOL)sendFormHTML:(const char *)html length:(size_t)len submitterKey:(int)key;
- (BOOL)jsSendFormNode:(PfNode *)form submitter:(PfNode *)submitter;
- (void)jsResumeHeld;
- (BOOL)formAction:(const PfForm *)f into:(char *)buf size:(size_t)bufsz;
- (NSString *)promptWithTitle:(NSString *)title;
- (void)loadImage:(NSString *)linkValue;
- (void)imageThread:(NSValue *)v;
- (void)imageDone:(NSValue *)v;
- (void)layoutImagesThread:(NSArray *)jobs;
- (void)layoutImageDone:(NSValue *)v;
- (void)loadLayoutImages:(NSArray *)found background:(const char *)bg base:(const char *)base;
- (void)rebuildBookmarkMenu;
- (void)updateNavButtons;
- (void)setStatus:(NSString *)text;
- (int)showRenderedHTML:(const char *)body length:(size_t)len baseURL:(const char *)base;
- (BOOL)textView:(NSTextView *)tv clickedOnLink:(id)link atIndex:(unsigned)charIndex;
- (void)setLoading:(BOOL)loading;
- (void)loadThread:(NSValue *)v;
- (void)loadDone:(NSValue *)v;
- (void)stopAction:(id)sender;
- (void)showResponse:(HttpResponse *)resp push:(BOOL)push requested:(const char *)requested
                note:(NSString *)note seconds:(double)secs;
- (void)followURL:(NSString *)url;
- (void)jsStart:(HttpResponse *)resp;
- (void)jsTeardown;
- (void)jsFree:(PfScript *)s;
- (BOOL)jsAfterCall;
- (void)jsArmTimer;
- (void)jsRenderNow;
- (void)jsClickLink:(unsigned long)n;
- (void)jsThread:(NSValue *)v;
- (void)jsScriptsDone:(NSValue *)v;
- (void)jsTimerFired:(NSTimer *)t;
- (void)jsDialog:(NSMutableDictionary *)d;
- (void)jsStartNet:(NSValue *)v;
- (void)jsNetThread:(NSValue *)v;
- (void)jsNetDone:(NSValue *)v;
- (void)jsDeliver:(PfNetJob *)j;
- (void)jsCancelNet:(NSArray *)a;
@end

@implementation PfBrowser

/* New window, cascaded from the last one; loads url if given. */
+ (PfBrowser *)openWindowWithURL:(NSString *)url {
    PfBrowser *b = [[PfBrowser alloc] init];
    if (!g_browsers) g_browsers = [[NSMutableArray alloc] init];
    [g_browsers addObject:b];   /* the array owns it until its window closes */
    [b release];
    [b createUI];
    if (url && [url length]) [b openStartURL:url];
    return b;
}

+ (void)refreshAllBookmarkMenus {
    unsigned i;
    for (i = 0; i < [g_browsers count]; i++)
        [[g_browsers objectAtIndex:i] rebuildBookmarkMenu];
}

+ (void)rerenderAll {
    unsigned i;
    for (i = 0; i < [g_browsers count]; i++)
        [[g_browsers objectAtIndex:i] rerender];
}

+ (void)reskinAll {
    unsigned i;
    for (i = 0; i < [g_browsers count]; i++) {
        PfBrowser *b = [g_browsers objectAtIndex:i];
        [b applySkin];
        [b rerender];
    }
}

- (NSWindow *)window {
    return window;
}

/* Session: the open windows (page and frame), saved at quit and reopened
 * at the next launch. Back/Forward lists are not kept. Windows are saved
 * back to front so the front window ends up in front again. */
+ (void)saveSession {
    NSMutableArray *list = [NSMutableArray array];
    NSMutableArray *browsers = [NSMutableArray array];
    NSArray *order = [NSApp orderedWindows];   /* front to back */
    unsigned k;
    int i;
    /* Windows not in the on-screen order (e.g. minimized) go first, at the back. */
    for (k = 0; k < [g_browsers count]; k++) {
        PfBrowser *b = [g_browsers objectAtIndex:k];
        if (![order containsObject:b->window]) [browsers addObject:b];
    }
    for (i = (int)[order count] - 1; i >= 0; i--) {
        id d = [[order objectAtIndex:i] delegate];
        if ([d isKindOfClass:[PfBrowser class]] && [g_browsers containsObject:d] &&
            ![browsers containsObject:d])
            [browsers addObject:d];
    }
    for (k = 0; k < [browsers count]; k++) {
        PfBrowser *b = [browsers objectAtIndex:k];
        [list addObject:[NSDictionary dictionaryWithObjectsAndKeys:
                            (b->pageURL[0] ? [NSString stringWithUTF8String:b->pageURL] : @""), @"url",
                            [b->window stringWithSavedFrame], @"frame", nil]];
    }
    [[NSUserDefaults standardUserDefaults] setObject:list forKey:@"Session"];
}

/* Reopen the saved windows. Returns NO if there was nothing to reopen. */
+ (BOOL)restoreSession {
    NSArray *list = [[NSUserDefaults standardUserDefaults] arrayForKey:@"Session"];
    unsigned i, opened = 0;
    for (i = 0; i < [list count] && i < 20; i++) {
        NSDictionary *d = [list objectAtIndex:i];
        NSString *u, *f;
        PfBrowser *b;
        if (![d isKindOfClass:[NSDictionary class]]) continue;
        u = [d objectForKey:@"url"];
        f = [d objectForKey:@"frame"];
        if (![u isKindOfClass:[NSString class]] ||
            !([u hasPrefix:@"http://"] || [u hasPrefix:@"https://"] || [u length] == 0)) continue;
        b = [PfBrowser openWindowWithURL:[u length] ? u : nil];
        if ([f isKindOfClass:[NSString class]] && [f length]) {
            [b->window setFrameFromString:f];
            [b applySkin];   /* lay out for the restored size */
        }
        opened++;
    }
    return opened > 0;
}

/* The window is closing: drop its loads (their threads still hold a
 * reference to this object until they finish; bumping loadGen makes
 * their results be thrown away), then let it go. */
- (void)windowWillClose:(NSNotification *)n {
    if (currentLoad) {
        currentLoad->cancel = 1;
        currentLoad = NULL;
    }
    loadGen++;
    [self jsTeardown];           /* its timer holds this object */
    [throbber setSpinning:NO];   /* its timer holds the view */
    [NSObject cancelPreviousPerformRequestsWithTarget:self];
    [contentView setDelegate:nil];
    [window setDelegate:nil];
    [[self retain] autorelease];   /* outlive this notification */
    [g_browsers removeObject:self];
}

- (void)dealloc {
    [self jsTeardown];
    [netJobs release];
    [imgCache release];
    [lastStyle release];
    [backBtn release];
    [fwdBtn release];
    [urlField release];
    [goBtn release];
    [bookmarkBtn release];
    [bookmarkMenu release];
    [reloadBtn release];
    [stopBtn release];
    [homeBtn release];
    [logoBtn release];
    [locLabel release];
    [throbber release];
    [contentView release];
    [statusBar release];
    pf_page_free(formPage);
    [window release];
    [super dealloc];
}

- (void)createUI {
    static NSPoint cascade = { 0, 0 };
    history_init(&history);
    pageTitle[0] = '\0';
    viewSource = 0;
    formPage = NULL;
    pageURL[0] = '\0';

    /* Create window */
    window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(50, 50, 860, 650)
        styleMask:(NSTitledWindowMask | NSClosableWindowMask |
                   NSMiniaturizableWindowMask | NSResizableWindowMask)
        backing:NSBackingStoreBuffered
        defer:NO];

    [window setTitle:@"PocketFox"];
    [window setMinSize:NSMakeSize(500, 400)];
    [window setReleasedWhenClosed:NO];   /* released in dealloc */
    [window setDelegate:self];           /* windowWillClose:, and menu actions reach us */
    cascade = [window cascadeTopLeftFromPoint:cascade];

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
    [urlField setDelegate:self];   /* controlTextDidChange: completes from History */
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
    [bookmarkBtn setBezelStyle:NSSmallSquareBezelStyle];   /* 10.4+; the rounded bezel clipped the "+" */
    [bookmarkBtn setToolTip:@"Bookmark this page (Cmd-D)"];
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

    /* Classic skin controls (hidden in the plain skin; applySkin places them) */
    reloadBtn = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 58, 50)];
    [reloadBtn setTarget:self];
    [reloadBtn setAction:@selector(reloadAction:)];
    [content addSubview:reloadBtn];
    stopBtn = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 58, 50)];
    [stopBtn setTarget:self];
    [stopBtn setAction:@selector(stopAction:)];
    [stopBtn setEnabled:NO];
    [content addSubview:stopBtn];
    homeBtn = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 58, 50)];
    [homeBtn setTarget:self];
    [homeBtn setAction:@selector(homeAction:)];
    [content addSubview:homeBtn];
    locLabel = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 66, 18)];
    [locLabel setEditable:NO];
    [locLabel setSelectable:NO];
    [locLabel setBezeled:NO];
    [locLabel setDrawsBackground:NO];
    [locLabel setAlignment:NSRightTextAlignment];
    [locLabel setFont:[NSFont boldSystemFontOfSize:11]];
    [locLabel setStringValue:@"Location:"];
    [content addSubview:locLabel];
    logoBtn = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 48, 48)];
    [logoBtn setBordered:NO];
    [logoBtn setImage:pf_skin_logo_mark()];
    [logoBtn setImagePosition:NSImageOnly];
    [logoBtn setTarget:self];
    [logoBtn setAction:@selector(logoAction:)];
    [logoBtn setToolTip:@"Elyan Labs - elyanlabs.ai"];
    [content addSubview:logoBtn];
    throbber = [[PfThrobber alloc] initWithFrame:NSMakeRect(0, 0, 48, 48)];
    [content addSubview:throbber];

    /* ---- Content area ---- */
    scrollView = [[NSScrollView alloc]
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
    [contentView setUsesFindPanel:YES];   /* Cmd-F works on the page text */
    /* Links keep their own colour (purple when visited); only the hand
     * cursor comes from here. 10.3+. */
    if ([contentView respondsToSelector:@selector(setLinkTextAttributes:)])
        [contentView setLinkTextAttributes:[NSDictionary dictionaryWithObject:
                                               [NSCursor pointingHandCursor]
                                                                       forKey:NSCursorAttributeName]];
    [contentView setFont:[NSFont fontWithName:@"Monaco" size:ZOOM(11)]];
    [contentView setMinSize:NSMakeSize(0, sz.height)];
    [contentView setMaxSize:NSMakeSize(FLT_MAX, FLT_MAX)];
    [contentView setVerticallyResizable:YES];
    [contentView setHorizontallyResizable:NO];
    [contentView setAutoresizingMask:NSViewWidthSizable];
    [[contentView textContainer] setContainerSize:NSMakeSize(sz.width, FLT_MAX)];
    [[contentView textContainer] setWidthTracksTextView:YES];

    [scrollView setDocumentView:contentView];
    [content addSubview:scrollView];
    [scrollView release];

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

    [self applySkin];
    [self showWelcome];
    [window makeKeyAndOrderFront:nil];
}

/* Lay the window out for the current skin. Both skins use the same
 * controls; the Classic one shows a second toolbar row. Frames come from
 * the window's current size, so this also works on a resized window. */
- (void)applySkin {
    NSRect b = [[window contentView] bounds];
    float W = (float)b.size.width, H = (float)b.size.height, top;
    NSButton *row[5];
    NSString *names[5];
    int i;
    unsigned topLeft = NSViewMaxXMargin | NSViewMinYMargin;
    unsigned topRight = NSViewMinXMargin | NSViewMinYMargin;

    row[0] = backBtn; row[1] = fwdBtn; row[2] = reloadBtn; row[3] = stopBtn; row[4] = homeBtn;
    names[0] = @"Back"; names[1] = @"Forward"; names[2] = @"Reload";
    names[3] = @"Stop"; names[4] = @"Home";

    if (RETRO) {
        float y = H - 88;   /* the Location row */
        /* Big icon buttons, Aqua square bezels */
        for (i = 0; i < 5; i++) {
            [row[i] setFrame:NSMakeRect(8 + 60 * i, H - 56, 58, 50)];
            [row[i] setBezelStyle:NSRegularSquareBezelStyle];
            [row[i] setImage:pf_skin_icon(PF_ICON_BACK + i)];
            [row[i] setImagePosition:NSImageAbove];
            [row[i] setTitle:names[i]];
            [row[i] setFont:[NSFont systemFontOfSize:10]];
            [row[i] setAutoresizingMask:topLeft];
            [row[i] setHidden:NO];
        }
        [throbber setFrame:NSMakeRect(W - 56, H - 55, 48, 48)];
        [logoBtn setFrame:NSMakeRect(W - 56 - 6 - 48, H - 55, 48, 48)];
        [logoBtn setAutoresizingMask:topRight];
        [logoBtn setHidden:NO];
        [throbber setAutoresizingMask:topRight];
        [throbber setHidden:NO];
        [locLabel setFrame:NSMakeRect(6, y + 4, 66, 18)];
        [locLabel setAutoresizingMask:topLeft];
        [locLabel setHidden:NO];
        [urlField setFrame:NSMakeRect(76, y + 1, W - 76 - 194, 24)];
        [goBtn setFrame:NSMakeRect(W - 186, y - 1, 50, 28)];
        [bookmarkBtn setFrame:NSMakeRect(W - 132, y + 1, 26, 24)];
        [bookmarkMenu setFrame:NSMakeRect(W - 102, y - 1, 92, 28)];
        top = y - 6;
        [contentView setBackgroundColor:pf_skin_page_color()];
        [statusBar setBezeled:YES];
        [statusBar setBezelStyle:NSTextFieldSquareBezel];
        [statusBar setDrawsBackground:YES];
        [statusBar setBackgroundColor:[NSColor controlColor]];
        [statusBar setTextColor:[NSColor blackColor]];
    } else {
        for (i = 0; i < 2; i++) {
            [row[i] setFrame:NSMakeRect(10 + 34 * i, H - 34, 30, 28)];
            [row[i] setBezelStyle:NSRoundedBezelStyle];
            [row[i] setImage:nil];
            [row[i] setImagePosition:NSNoImage];
            [row[i] setTitle:i == 0 ? @"<" : @">"];
            [row[i] setFont:[NSFont systemFontOfSize:13]];
            [row[i] setAutoresizingMask:topLeft];
        }
        [reloadBtn setHidden:YES];
        [stopBtn setHidden:YES];
        [homeBtn setHidden:YES];
        [throbber setHidden:YES];
        [logoBtn setHidden:YES];
        [locLabel setHidden:YES];
        [urlField setFrame:NSMakeRect(82, H - 32, W - 82 - 194, 24)];
        [goBtn setFrame:NSMakeRect(W - 186, H - 34, 50, 28)];
        [bookmarkBtn setFrame:NSMakeRect(W - 132, H - 32, 26, 24)];
        [bookmarkMenu setFrame:NSMakeRect(W - 102, H - 34, 92, 28)];
        top = H - 39;
        [contentView setBackgroundColor:[NSColor whiteColor]];
        [statusBar setBezeled:NO];
        [statusBar setDrawsBackground:NO];
        [statusBar setTextColor:[NSColor grayColor]];
    }
    /* The top row stays at the top when the window is made taller. */
    [urlField setAutoresizingMask:NSViewWidthSizable | NSViewMinYMargin];
    [goBtn setAutoresizingMask:topRight];
    [bookmarkBtn setAutoresizingMask:topRight];
    [bookmarkMenu setAutoresizingMask:topRight];
    [scrollView setFrame:NSMakeRect(10, 26, W - 20, top - 26)];
    [statusBar setFrame:NSMakeRect(10, 3, W - 20, RETRO ? 19 : 20)];
    [self setLoading:currentLoad != NULL];
    [[window contentView] setNeedsDisplay:YES];
}

/* The start page (also Home). */
- (void)showWelcome {
    [self jsTeardown];
    [contentView setBackgroundColor:RETRO ? pf_skin_page_color() : [NSColor whiteColor]];
    [contentView setString:
        @"   ____            _        _   _____          \n"
        @"  |  _ \\ ___   ___| | _____| |_|  ___|____  __\n"
        @"  | |_) / _ \\ / __| |/ / _ \\ __| |_ / _ \\ \\/ /\n"
        @"  |  __/ (_) | (__|   <  __/ |_|  _| (_) >  < \n"
        @"  |_|   \\___/ \\___|_|\\_\\___|\\__|_|  \\___/_/\\_\\\n"
        @"\n"
        @"  Modern HTTPS on PowerPC Mac OS X Tiger\n"
        @"  Version 3.0 — TLS 1.3 via mbedTLS 4.1 LTS\n\n"
        @"  Enter a URL and press Go (or Return).\n\n"
        @"  Features:\n"
        @"    - TLS 1.3 and 1.2 (HTTPS) and plain HTTP\n"
        @"    - Reader Mode (Cmd+R): just the article\n"
        @"    - Clickable links, Back/Forward, Bookmarks\n"
        @"    - Stop (Cmd+.) while a page loads\n"
        @"    - View Source (Cmd+U)\n\n"
        @"  Try:  example.com  |  http://info.cern.ch  |  wttr.in/Paris\n\n"
        @"  github.com/Scottcjn/pocketfox\n"];
    [contentView setFont:[NSFont fontWithName:@"Monaco" size:ZOOM(11)]];
    {   /* the Elyan Labs beaker logo above the banner */
        NSTextAttachment *att = [[NSTextAttachment alloc] init];
        NSTextAttachmentCell *cell = [[NSTextAttachmentCell alloc] initImageCell:pf_skin_logo_full()];
        NSAttributedString *pic;
        [att setAttachmentCell:cell];
        [cell release];
        pic = [NSAttributedString attributedStringWithAttachment:att];
        [att release];
        [[contentView textStorage] insertAttributedString:[[[NSAttributedString alloc]
                                                               initWithString:@"\n\n"] autorelease]
                                                  atIndex:0];
        [[contentView textStorage] insertAttributedString:pic atIndex:0];
        [[contentView textStorage] insertAttributedString:[[[NSAttributedString alloc]
                                                               initWithString:@"  "] autorelease]
                                                  atIndex:0];
    }
}

- (void)rebuildBookmarkMenu {
    [bookmarkMenu removeAllItems];
    [bookmarkMenu addItemWithTitle:@"Bookmarks"];

    if (g_bookmarks.count == 0) {
        [bookmarkMenu addItemWithTitle:@"(no bookmarks)"];
        [[bookmarkMenu lastItem] setEnabled:NO];
    } else {
        int i;
        for (i = 0; i < g_bookmarks.count; i++) {
            NSString *title = [NSString stringWithUTF8String:g_bookmarks.titles[i]];
            if (!title) title = [NSString stringWithCString:g_bookmarks.titles[i]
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

/* One tap-to-load image. The background thread fetches and decodes it
 * straight to display size; the main thread only wraps the pixels. */
typedef struct {
    char           url[2048];
    char           link[2100];     /* the placeholder's link value, to find it again */
    int            gen;            /* loadGen when started: page still showing? */
    int            rseq;           /* renderSeq when started: same drawing of it? */
    int            maxpx;          /* longest side to decode to */
    volatile int   cancel;
    unsigned char *rgba;           /* premultiplied RGBA, w*h*4 */
    int            w, h, srcw, srch;
    size_t         bytes;          /* image file size */
    char           error[256];
    /* classic layout images */
    unsigned long  pos;            /* attachment character index */
    int            dispw, disph;   /* size the page asked for, 0 = the image's own */
    int            background;     /* <body background>: tile it */
} PfImageJob;

static double now_s(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static NSString *kb(size_t n) {
    return n >= 1024 ? [NSString stringWithFormat:@"%lu KB", (unsigned long)((n + 512) / 1024)]
                     : [NSString stringWithFormat:@"%lu bytes", (unsigned long)n];
}

- (void)setLoading:(BOOL)loading {
    /* The Classic skin has its own Stop button, so Go stays Go there. */
    [goBtn setTitle:(loading && !RETRO) ? @"Stop" : @"Go"];
    [stopBtn setEnabled:loading];
    [throbber setSpinning:loading && RETRO];
}

- (void)navigateTo:(NSString *)urlString pushHistory:(BOOL)push {
    [self navigateTo:urlString pushHistory:push post:nil];
}

/* post: a form body to send as application/x-www-form-urlencoded, or nil
 * for a normal GET. A POST never comes from or goes into the page cache. */
- (void)navigateTo:(NSString *)urlString pushHistory:(BOOL)push post:(NSData *)post {
    PfLoad *job;
    HttpResponse *cached;
    const char *url;
    BOOL lite = NO;

    /* Add scheme if missing (links and history always have one) */
    if (![urlString hasPrefix:@"http://"] && ![urlString hasPrefix:@"https://"]) {
        urlString = [@"https://" stringByAppendingString:urlString];
    }
    /* Text-only editions of heavy news sites: CNN's front page is 7 MB,
     * lite.cnn.com 270 KB. */
    if (g_preferLite && !post) {
        char litebuf[2048];
        if (pf_lite_rewrite([urlString UTF8String], litebuf, sizeof(litebuf))) {
            NSString *l = [NSString stringWithUTF8String:litebuf];
            if (l) { urlString = l; lite = YES; }
        }
    }
    [urlField setStringValue:urlString];
    url = [urlString UTF8String];
    if (!url || strlen(url) >= sizeof(job->url)) {
        [self setStatus:@"URL too long"];
        return;
    }

    /* A newer navigation replaces any load still running. */
    if (currentLoad) {
        currentLoad->cancel = 1;
        currentLoad = NULL;
    }
    loadGen++;

    /* Back/Forward and re-renders of this page come from the compressed
     * page cache: no network, no TLS, no waiting. */
    if (!post && !push && !skipCache && (cached = pf_cache_get(url)) != NULL) {
        [self setLoading:NO];
        [self showResponse:cached push:NO requested:url note:@"from cache" seconds:0.0];
        http_response_free(cached);
        return;
    }

    skipCache = NO;
    job = (PfLoad *)calloc(1, sizeof(PfLoad));
    if (!job) { [self setStatus:@"Out of memory"]; return; }
    strcpy(job->url, url);
    if (post) {
        job->post_len = [post length];
        job->post = (char *)malloc(job->post_len + 1);
        if (!job->post) { free(job); [self setStatus:@"Out of memory"]; return; }
        memcpy(job->post, [post bytes], job->post_len);
        job->post[job->post_len] = '\0';
    }
    job->gen = loadGen;
    job->push = push;
    job->lite = lite;
    job->started = now_s();
    currentLoad = job;
    [self setLoading:YES];
    [self setStatus:[NSString stringWithFormat:@"Loading %@...", urlString]];
    /* The current page stays on screen and readable while this runs. */
    [NSThread detachNewThreadSelector:@selector(loadThread:) toTarget:self
                           withObject:[NSValue valueWithPointer:job]];
}

/* Background thread: fetch (http_fetch serializes with any older load that
 * is still winding down), then hand the result to the main thread. */
- (void)loadThread:(NSValue *)v {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    PfLoad *job = (PfLoad *)[v pointerValue];
    if (job->post)
        job->resp = http_post(job->url, 10, &job->cancel, PF_FETCH_PAGE,
                              "application/x-www-form-urlencoded", job->post, job->post_len);
    else
        job->resp = http_fetch_opts(job->url, 10, &job->cancel, PF_FETCH_PAGE);
    [self performSelectorOnMainThread:@selector(loadDone:) withObject:v waitUntilDone:NO];
    [pool release];
}

- (void)loadDone:(NSValue *)v {
    PfLoad *job = (PfLoad *)[v pointerValue];
    if (job->gen == loadGen && job->resp && job->resp->not_page) {
        /* A file, not a page: the Downloads window fetches it again, on
         * its own connection, resumably. The current page stays. */
        NSString *u = [NSString stringWithUTF8String:job->resp->final_url];
        currentLoad = NULL;
        [self setLoading:NO];
        if (u && !job->post) {
            [[PfDownloads shared] downloadURL:u headers:job->resp->headers];
            [self setStatus:[NSString stringWithFormat:@"Downloading %@", [u lastPathComponent]]];
            [urlField setStringValue:pageURL[0] ? [NSString stringWithUTF8String:pageURL] : @""];
        } else {
            [self setStatus:@"The server answered with a file PocketFox cannot show"];
        }
    } else if (job->gen == loadGen) {      /* still the page the user wants */
        currentLoad = NULL;
        [self setLoading:NO];
        if (!job->post) pf_cache_put(job->url, job->resp);   /* keeps 200s only; never a POST answer */
        [self showResponse:job->resp push:job->push requested:job->url
                      note:job->lite ? [NSString stringWithFormat:@"text-only edition, %.1f s",
                                                 now_s() - job->started] : nil
                   seconds:now_s() - job->started];
    }
    http_response_free(job->resp);
    free(job->post);
    free(job);
}

- (void)stopAction:(id)sender {
    if (!currentLoad) return;
    currentLoad->cancel = 1;     /* loadDone reports "Stopped" */
    [self setStatus:@"Stopping..."];
}

- (void)showResponse:(HttpResponse *)resp push:(BOOL)push requested:(const char *)requested
                note:(NSString *)note seconds:(double)secs {
    int nlinks = 0;
    NSString *status;

    if (!resp || resp->status_code < 0) {
        BOOL stopped = resp && strcmp(resp->error, "Stopped") == 0;
        /* A stopped load leaves the old page in place. */
        if (!stopped) {
            [self jsTeardown];
            [contentView setBackgroundColor:RETRO ? pf_skin_page_color() : [NSColor whiteColor]];
            [contentView setString:resp ? [NSString stringWithFormat:@"Error: %s", resp->error]
                                        : @"Error: out of memory"];
        }
        [self setStatus:stopped ? @"Stopped" : @"Failed"];
        return;
    }

    /* A new page: the old one's scripts and pictures go. */
    [self jsTeardown];
    [imgCache removeAllObjects];

    /* Update URL bar with final URL (after redirects) */
    {
        NSString *finalUrl = [NSString stringWithUTF8String:resp->final_url];
        if (finalUrl) [urlField setStringValue:finalUrl];
    }

    /* Title */
    pf_extract_title(resp->body, resp->body_len, pageTitle, sizeof(pageTitle));
    {
        NSString *wtitle = pageTitle[0] ? [NSString stringWithUTF8String:pageTitle] : nil;
        [window setTitle:wtitle ? [NSString stringWithFormat:@"%@ - PocketFox", wtitle]
                                : @"PocketFox"];
    }

    /* Content */
    if (viewSource) {
        NSString *displayText;
        [contentView setBackgroundColor:RETRO ? pf_skin_page_color() : [NSColor whiteColor]];
        displayText = [NSString stringWithUTF8String:resp->body];
        if (!displayText)
            displayText = [NSString stringWithCString:resp->body
                                             encoding:NSISOLatin1StringEncoding];
        if (!displayText) displayText = @"(Could not decode response)";
        [contentView setString:displayText];
        [contentView setFont:[NSFont fontWithName:@"Monaco" size:ZOOM(11)]];
    } else {
        nlinks = [self showRenderedHTML:resp->body length:resp->body_len
                                baseURL:resp->final_url];
        [self jsStart:resp];
    }
    [contentView scrollRangeToVisible:NSMakeRange(0, 0)];

    /* Status bar: what the page cost to get. */
    status = [NSString stringWithFormat:@"HTTP %d | %@", resp->status_code, kb(resp->body_len)];
    if (resp->wire_len && resp->wire_len < resp->body_len)
        status = [status stringByAppendingFormat:@" (%@ compressed)", kb(resp->wire_len)];
    if (resp->truncated) status = [status stringByAppendingString:@" | TRUNCATED"];
    if (resp->error[0])
        status = [status stringByAppendingFormat:@" | %s", resp->error];
    if (resp->redirect_count > 0)
        status = [status stringByAppendingFormat:@" | %d redirect(s)", resp->redirect_count];
    if (resp->reused) status = [status stringByAppendingString:@" | same connection"];
    else if (resp->tls_resumed) status = [status stringByAppendingString:@" | TLS resumed"];
    if (nlinks > 0) status = [status stringByAppendingFormat:@" | %d links", nlinks];
    if (!viewSource && lastStyle) status = [status stringByAppendingFormat:@" | %@", lastStyle];
    if (note) status = [status stringByAppendingFormat:@" | %@", note];
    else status = [status stringByAppendingFormat:@" | %.1f s", secs];
    if (js) status = [status stringByAppendingString:@" | running scripts..."];
    [self setStatus:status];

    if (push) {
        history_push(&history, resp->final_url);
        [self updateNavButtons];
        /* A new visit (not Back, not a re-render) goes in the History menu. */
        if (resp->status_code >= 200 && resp->status_code < 300)
            pf_history_visit(resp->final_url, pageTitle, time(NULL));
    }
    (void)requested;
}

/* Font for a styled run. Headings and bold use the system font's bold face;
 * italic is done with NSObliquenessAttributeName by the caller because
 * Lucida Grande, the Tiger/Leopard system font, has no italic face. */
static NSFont *font_for_style(unsigned style) {
    unsigned h = PF_HEADING_LEVEL(style);
    if (RETRO) {   /* the 90s default: Times for text, Courier for code */
        static const float rs[7] = { 0, 24, 20, 17, 15, 14, 13 };
        if (h) return named_font(@"Times-Bold", ZOOM(rs[h]), YES);
        if (style & PF_MONO)
            return named_font((style & PF_BOLD) ? @"Courier-Bold" : @"Courier", ZOOM(13),
                              (style & PF_BOLD) != 0);
        if (style & PF_BOLD) return named_font(@"Times-Bold", ZOOM(14), YES);
        return nil;
    }
    if (h) {
        static const float sizes[7] = { 0, 20, 17, 15, 13, 12, 12 };
        return [NSFont boldSystemFontOfSize:ZOOM(sizes[h])];
    }
    if (style & PF_MONO) {
        NSFont *m = [NSFont fontWithName:@"Monaco" size:ZOOM(11)];
        if (m && (style & PF_BOLD))
            m = [[NSFontManager sharedFontManager] convertFont:m toHaveTrait:NSBoldFontMask];
        return m;
    }
    if (style & PF_BOLD) return [NSFont boldSystemFontOfSize:ZOOM(12)];
    return nil;
}

/* Render HTML into the content view with clickable links. Returns the number
 * of links made clickable (http/https targets only). */
- (int)showRenderedHTML:(const char *)body length:(size_t)len baseURL:(const char *)base {
    PfPage *page;
    NSString *text;
    BOOL utf8 = YES, layout = NO;
    NSColor *linkC = nil, *vlinkC = nil;
    NSArray *layoutImages = nil;

    /* Which era is the page from? Automatic detection, unless the View
     * menu says otherwise. Reader Mode still takes article pages; a page
     * it leaves alone is drawn as its era drew it. */
    PfDetect det;
    BOOL classic;
    /* The document scripts made from the page: <noscript> hidden, and drawn
     * in the style the page was first detected as (a page that needed
     * JavaScript is detected again, now that it has run). */
    unsigned so = jsRender ? PF_OPT_SCRIPTED : 0;
    renderSeq++;
    pf_detect_page(body, len, &det);
    if (jsRender && lastDetStyle != PF_STYLE_SCRIPT) det.style = lastDetStyle;
    if (!jsRender) {
        lastDetStyle = det.style;
        lastScripts = det.scripts;
    }
    if (g_pageStyle == 1) det.style = PF_STYLE_CLASSIC;
    else if (g_pageStyle == 2) det.style = PF_STYLE_MODERN;
    classic = g_layout && det.style == PF_STYLE_CLASSIC;
    if (classic && !g_readerMode) {
        page = pf_render_page_opts(body, len, PF_OPT_LAYOUT | so);
        layout = page != NULL;
    } else {
        page = pf_render_page_opts(body, len, (g_readerMode ? PF_OPT_READER : 0) | so);
        if (classic && page && !page->reader) {
            PfPage *lp = pf_render_page_opts(body, len, PF_OPT_LAYOUT | so);
            if (lp) { pf_page_free(page); page = lp; layout = YES; }
        }
    }
    [lastStyle release];
    lastStyle = [(page && page->reader ? @"Reader"
                  : [NSString stringWithUTF8String:pf_detect_style_name(det.style)]) retain];
    [contentView setBackgroundColor:RETRO ? pf_skin_page_color() : [NSColor whiteColor]];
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

    baseAttrs = [NSDictionary dictionaryWithObject:RETRO ? named_font(@"Times-Roman", ZOOM(14), NO)
                                                         : [NSFont systemFontOfSize:ZOOM(12)]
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
            NSMutableSet *visited = nil;   /* Classic skin: pages in History show purple */
            if (layout) {
                linkC = pf_layout_color(page->body.link);
                vlinkC = pf_layout_color(page->body.vlink);
            }
            if (RETRO || vlinkC) {
                size_t hn = pf_history_count(), hi;
                visited = [NSMutableSet setWithCapacity:hn];
                for (hi = 0; hi < hn; hi++) {
                    const char *hu;
                    NSString *hs;
                    if (pf_history_get(hi, &hu, NULL, NULL) == 0 &&
                        (hs = [NSString stringWithUTF8String:hu]) != nil)
                        [visited addObject:hs];
                }
            }
            if (utf8) {
                pf_page_utf16_ranges(page, st, ln);
            } else {
                for (k = 0; k < page->nlinks; k++) {
                    st[k] = (unsigned long)page->links[k].start;
                    ln[k] = (unsigned long)(page->links[k].end - page->links[k].start);
                }
            }
            for (k = 0; k < page->nlinks; k++) {
                char absurl[2048], vis[2048];
                const char *visKey = NULL;   /* the URL that decides "visited" */
                NSString *target;
                if (ln[k] == 0 || st[k] + ln[k] > textLen) continue;
                const char *href = page->links[k].href;
                size_t fl = strlen(PF_HREF_FORM), il = strlen(PF_HREF_IMAGE),
                       jl = strlen(PF_HREF_JS);
                if (strncmp(href, PF_HREF_JS, jl) == 0) {
                    /* a link of the scripted page: clicks go to its scripts first */
                    unsigned long n = strtoul(href + jl, NULL, 10);
                    snprintf(absurl, sizeof(absurl), "%s", href);
                    if (js && n < js->nlinks &&
                        pf_resolve_url(base, js->hrefs[n], vis, sizeof(vis)) == PF_URL_OK)
                        visKey = vis;
                } else if (strncmp(href, PF_HREF_FORM, fl) == 0) {
                    snprintf(absurl, sizeof(absurl), "%s", href);     /* index into formPage->forms */
                } else if (strncmp(href, PF_HREF_IMAGE, il) == 0) {
                    char img[2048];
                    if (pf_resolve_url(base, href + il, img, sizeof(img)) != PF_URL_OK) continue;
                    snprintf(absurl, sizeof(absurl), "%s%s", PF_HREF_IMAGE, img);
                } else if (pf_resolve_url(base, href, absurl, sizeof(absurl)) != PF_URL_OK) {
                    continue;   /* #fragment, mailto:, javascript: ... stay plain text */
                }
                target = [NSString stringWithUTF8String:absurl];
                if (!target) continue;
                [as addAttributes:[NSDictionary dictionaryWithObjectsAndKeys:
                                      target, NSLinkAttributeName,
                                      [visited containsObject:visKey ? [NSString stringWithUTF8String:visKey]
                                                                     : target]
                                          ? (vlinkC ? vlinkC : RETRO ? pf_skin_visited_color()
                                                                     : [NSColor blueColor])
                                          : (linkC ? linkC : RETRO ? pf_skin_link_color()
                                                                   : [NSColor blueColor]),
                                      NSForegroundColorAttributeName,
                                      [NSNumber numberWithInt:1], NSUnderlineStyleAttributeName,
                                      nil]
                            range:NSMakeRange(st[k], ln[k])];
                linked++;
            }
        }
        free(st);
        free(ln);
    }

    if (layout) {
        NSFont *bf = [baseAttrs objectForKey:NSFontAttributeName];
        NSColor *bg = pf_layout_color(page->body.bgcolor);
        layoutImages = pf_layout_apply(as, page, utf8, bf ? [bf pointSize] : 14.0f,
                                       [[contentView textContainer] containerSize].width);
        if (bg) [contentView setBackgroundColor:bg];
    }
    if (det.style == PF_STYLE_SCRIPT) {
        /* Built by JavaScript: show what the page offers without it
         * (<noscript>, if any), then say plainly why it is thin. */
        NSString *why;
        if (jsRender)
            why = [NSString stringWithFormat:
                @"%@PocketFox ran this page's JavaScript, but the page still shows little "
                @"(%s): it may need features PocketFox does not have yet. "
                @"Try the site's mobile, \"lite\" or \"basic HTML\" version.\n",
                [[as string] length] ? @"\n\n" : @"", det.reason];
        else if (g_runJS)
            why = [NSString stringWithFormat:@"%@Running this page's JavaScript (%s)...\n",
                [[as string] length] ? @"\n\n" : @"", det.reason];
        else
            why = [NSString stringWithFormat:
                @"%@This page is built by JavaScript (%s), and running JavaScript is turned off "
                @"(View menu). Try the site's mobile, \"lite\" or \"basic HTML\" version.\n",
                [[as string] length] ? @"\n\n" : @"", det.reason];
        NSDictionary *wa = [NSDictionary dictionaryWithObjectsAndKeys:
            [NSFont systemFontOfSize:ZOOM(12)], NSFontAttributeName,
            [NSColor grayColor], NSForegroundColorAttributeName, nil];
        NSAttributedString *w = [[NSAttributedString alloc] initWithString:why attributes:wa];
        [as appendAttributedString:w];
        [w release];
    }
    [[contentView textStorage] setAttributedString:as];
    [as release];
    if (layout && ([layoutImages count] || page->body.background))
        [self loadLayoutImages:layoutImages background:page->body.background base:base];

    /* Keep the page while it has forms: a click on one reads its fields. */
    if (base != pageURL) snprintf(pageURL, sizeof(pageURL), "%s", base);
    pf_page_free(formPage);
    formPage = NULL;
    if (page->nforms > 0) formPage = page;
    else pf_page_free(page);
    return linked;
}

/* NSTextView delegate: a link was clicked. The link value is the absolute URL
 * string set in showRenderedHTML (an NSURL is accepted too). */
- (BOOL)textView:(NSTextView *)tv clickedOnLink:(id)link atIndex:(unsigned)charIndex {
    NSString *url = [link isKindOfClass:[NSURL class]] ? [(NSURL *)link absoluteString]
                                                       : [link description];
    if (!url || [url length] == 0) return NO;
    if ([url hasPrefix:@PF_HREF_FORM]) {
        [self submitForm:[[url substringFromIndex:[@PF_HREF_FORM length]] intValue]];
        return YES;
    }
    if ([url hasPrefix:@PF_HREF_IMAGE]) {
        [self loadImage:url];
        return YES;
    }
    if ([url hasPrefix:@PF_HREF_JS]) {
        [self jsClickLink:strtoul([url UTF8String] + strlen(PF_HREF_JS), NULL, 10)];
        return YES;
    }
    [self followURL:url];
    return YES;
}

/* Go to an http(s) link the user clicked (Cmd: in a new window). */
- (void)followURL:(NSString *)url {
    char real[2048];
    /* Search result links go through a click-tracking redirect; go
     * straight to the destination (one HTTPS request saved). */
    if (pf_unwrap_redirect([url UTF8String], real, sizeof(real))) {
        NSString *r = [NSString stringWithUTF8String:real];
        if (r) url = r;
    }
    /* Cmd-click: open in a new window, keep this page. */
    if ([[NSApp currentEvent] modifierFlags] & NSCommandKeyMask) {
        [PfBrowser openWindowWithURL:url];
        return;
    }
    viewSource = 0;
    [self navigateTo:url pushHistory:YES];
}

/* ---- Search forms ---- */

- (void)promptDone:(id)sender {
    [NSApp stopModalWithCode:[sender tag]];
}

/* A small modal panel with one text field (NSAlert's accessory view is
 * 10.5+, so build it by hand for Tiger). Returns nil if cancelled. */
- (NSString *)promptWithTitle:(NSString *)title {
    NSPanel *p = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 380, 112)
                                            styleMask:NSTitledWindowMask
                                              backing:NSBackingStoreBuffered defer:NO];
    NSTextField *label = [[[NSTextField alloc] initWithFrame:NSMakeRect(18, 76, 344, 20)] autorelease];
    NSTextField *field = [[[NSTextField alloc] initWithFrame:NSMakeRect(20, 46, 340, 24)] autorelease];
    NSButton *ok = [[[NSButton alloc] initWithFrame:NSMakeRect(272, 8, 92, 32)] autorelease];
    NSButton *cancel = [[[NSButton alloc] initWithFrame:NSMakeRect(180, 8, 92, 32)] autorelease];
    NSString *result = nil;
    int rc;

    [p setTitle:@"PocketFox"];
    [label setStringValue:title];
    [label setEditable:NO]; [label setBezeled:NO]; [label setDrawsBackground:NO];
    [ok setTitle:@"Search"]; [ok setBezelStyle:NSRoundedBezelStyle];
    [ok setKeyEquivalent:@"\r"]; [ok setTag:NSOKButton];
    [ok setTarget:self]; [ok setAction:@selector(promptDone:)];
    [cancel setTitle:@"Cancel"]; [cancel setBezelStyle:NSRoundedBezelStyle];
    [cancel setKeyEquivalent:@"\033"]; [cancel setTag:NSCancelButton];
    [cancel setTarget:self]; [cancel setAction:@selector(promptDone:)];
    [[p contentView] addSubview:label];
    [[p contentView] addSubview:field];
    [[p contentView] addSubview:ok];
    [[p contentView] addSubview:cancel];
    [p setInitialFirstResponder:field];
    [p center];
    rc = [NSApp runModalForWindow:p];
    if (rc == NSOKButton && [[field stringValue] length] > 0)
        result = [[[field stringValue] copy] autorelease];
    [p orderOut:nil];
    [p release];
    return result;
}

/* The form's action as an absolute URL in out, or NO (status set). */
- (BOOL)formAction:(const PfForm *)f into:(char *)buf size:(size_t)bufsz {
    switch (pf_resolve_url(pageURL, f->action, buf, bufsz)) {
    case PF_URL_OK:
        return YES;
    case PF_URL_SAME_DOC:      /* action="" : the page itself */
        snprintf(buf, bufsz, "%s", pageURL);
        return YES;
    default:
        [self setStatus:@"This form sends somewhere PocketFox cannot go"];
        return NO;
    }
}

- (void)submitForm:(int)idx {
    const PfForm *f;
    char action[2048];

    if (!formPage || idx < 0 || (size_t)idx >= formPage->nforms) return;
    f = &formPage->forms[idx];
    if (f->unsupported) {
        [self setStatus:@"This form uploads files, which PocketFox cannot send"];
        return;
    }
    if (f->simple) {           /* a search box: one question, sent as a link */
        NSString *text;
        char url[4096];
        int seq = renderSeq;
        modalForm = YES;       /* scripts must not change the page meanwhile */
        text = [self promptWithTitle:@"Search this site for:"];
        modalForm = NO;
        if (seq != renderSeq) { [self jsResumeHeld]; return; }   /* page gone (f with it) */
        if (text && [self jsOwnsForm:f]) {
            const char **values = (const char **)calloc(f->nfields + 1, sizeof(char *));
            size_t i;
            if (values) {
                for (i = 0; i < f->nfields; i++)
                    if (!strcmp(f->fields[i].name, f->field) &&
                        f->fields[i].type != PF_FIELD_HIDDEN && f->fields[i].type != PF_FIELD_SUBMIT) {
                        values[i] = [text UTF8String];
                        break;
                    }
                [self jsSubmitForm:f values:values checked:NULL submit:-1];
                free((void *)values);
            }
            [self jsResumeHeld];
            return;
        }
        [self jsResumeHeld];
        if (!text || ![self formAction:f into:action size:sizeof(action)]) return;
        if (pf_form_url(action, f, [text UTF8String], url, sizeof(url)) != 0 ||
            strlen(url) >= 2048) {
            [self setStatus:@"Search text too long"];
            return;
        }
        viewSource = 0;
        [self navigateTo:[NSString stringWithUTF8String:url] pushHistory:YES];
        return;
    }
    [self runFormPanel:f];
}

/* ---- Full forms: a panel built from the form's fields ---- */

#define FORM_LABEL_W 150.0f
#define FORM_CTRL_W  300.0f
#define FORM_TAG_SUBMIT 100    /* + field index; FORM_TAG_SUBMIT - 1 = no named button */

static BOOL field_shown(const PfField *x) {
    return x->type != PF_FIELD_HIDDEN && x->type != PF_FIELD_SUBMIT;
}

static NSString *ustr(const char *c) {
    NSString *s = c ? [NSString stringWithUTF8String:c] : nil;
    if (!s && c) s = [NSString stringWithCString:c encoding:NSISOLatin1StringEncoding];
    return s ? s : @"";
}

static float field_height(const PfField *x) {
    return x->type == PF_FIELD_TEXTAREA ? 84.0f : 30.0f;
}

/* Radio buttons in one group (same name) turn each other off. */
- (void)formRadio:(id)sender {
    unsigned i;
    NSString *group = [[sender cell] representedObject];
    for (i = 0; i < [formControls count]; i++) {
        id c = [formControls objectAtIndex:i];
        if (c != sender && [c isKindOfClass:[NSButton class]] &&
            [[[c cell] representedObject] isEqual:group])
            [c setState:NSOffState];
    }
    [sender setState:NSOnState];
}

/* A submit (or Cancel) button: required fields must be filled first. */
- (void)formButton:(id)sender {
    if ([sender tag] != 0 && formPage) {
        unsigned i;
        for (i = 0; i < [formControls count]; i++) {
            id c = [formControls objectAtIndex:i];
            if ([c isKindOfClass:[NSTextField class]] &&
                [[[c cell] representedObject] isEqual:@"required"] &&
                [[c stringValue] length] == 0) {
                NSBeep();
                [[c window] makeFirstResponder:c];
                return;
            }
        }
    }
    [NSApp stopModalWithCode:[sender tag]];
}

- (NSButton *)formPanelButton:(NSString *)title tag:(int)tag {
    NSButton *b = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 100, 32)] autorelease];
    [b setTitle:title];
    [b setBezelStyle:NSRoundedBezelStyle];
    [b setTag:tag];
    [b setTarget:self];
    [b setAction:@selector(formButton:)];
    [b sizeToFit];
    if ([b frame].size.width < 92) [b setFrameSize:NSMakeSize(92, 32)];
    return b;
}

- (void)runFormPanel:(const PfForm *)f {
    NSPanel *p;
    NSView *doc;
    NSScrollView *sv = nil;
    NSMutableArray *buttons = [NSMutableArray array];
    NSTextField *heading;
    float docH = 0, y, viewH, W = FORM_LABEL_W + FORM_CTRL_W + 40;
    size_t i, nsubmit = 0;
    int rc, seq;
    id first = nil;

    /* A load finishing while the panel is up (performSelectorOnMainThread
     * runs in modal mode too) would render a new page and free f. Drop it. */
    if (currentLoad) {
        currentLoad->cancel = 1;
        currentLoad = NULL;
        [self setLoading:NO];
    }
    loadGen++;

    for (i = 0; i < f->nfields; i++) {
        if (field_shown(&f->fields[i])) docH += field_height(&f->fields[i]) + 6;
        else if (f->fields[i].type == PF_FIELD_SUBMIT) nsubmit++;
    }
    docH += 8;
    viewH = docH > 360 ? 360 : docH;   /* long forms scroll */

    p = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, W, viewH + 100)
                                   styleMask:NSTitledWindowMask
                                     backing:NSBackingStoreBuffered defer:NO];
    [p setTitle:[NSString stringWithFormat:@"%@ - PocketFox", ustr(f->title)]];

    heading = [[[NSTextField alloc] initWithFrame:NSMakeRect(18, viewH + 64, W - 36, 20)] autorelease];
    [heading setStringValue:[NSString stringWithFormat:@"%@%@", ustr(f->title),
                                 f->method == PF_FORM_POST ? @"" : @"  (sent as a link)"]];
    [heading setFont:[NSFont boldSystemFontOfSize:13]];
    [heading setEditable:NO]; [heading setBezeled:NO]; [heading setDrawsBackground:NO];
    [[p contentView] addSubview:heading];
    {   /* where it goes: the user should see the host before sending a password */
        char action[2048];
        NSTextField *to = [[[NSTextField alloc] initWithFrame:NSMakeRect(18, viewH + 46, W - 36, 16)] autorelease];
        if (![self formAction:f into:action size:sizeof(action)]) { [p release]; return; }
        [to setStringValue:[NSString stringWithFormat:@"Sends to: %s", action]];
        [to setFont:[NSFont systemFontOfSize:10]];
        [to setTextColor:strncmp(action, "https://", 8) == 0 ? [NSColor darkGrayColor]
                                                             : [NSColor redColor]];
        [[to cell] setLineBreakMode:NSLineBreakByTruncatingMiddle];
        [to setEditable:NO]; [to setBezeled:NO]; [to setDrawsBackground:NO];
        [[p contentView] addSubview:to];
    }

    doc = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, W - 20, docH)] autorelease];
    [formControls release];
    formControls = [[NSMutableArray alloc] init];
    y = docH - 4;
    for (i = 0; i < f->nfields; i++) {
        const PfField *x = &f->fields[i];
        float h = field_height(x);
        NSView *ctrl = nil;
        id store = [NSNull null];
        if (!field_shown(x)) { [formControls addObject:store]; continue; }
        y -= h + 6;
        if (x->type != PF_FIELD_CHECKBOX && x->type != PF_FIELD_RADIO) {
            NSTextField *l = [[[NSTextField alloc] initWithFrame:
                                  NSMakeRect(4, y + h - 22, FORM_LABEL_W - 8, 18)] autorelease];
            NSString *lt = ustr(x->label);
            if ([lt hasSuffix:@":"]) lt = [lt substringToIndex:[lt length] - 1];   /* page's own colon */
            [l setStringValue:[NSString stringWithFormat:@"%@%@:", lt, x->required ? @" *" : @""]];
            [l setAlignment:NSRightTextAlignment];
            [[l cell] setLineBreakMode:NSLineBreakByTruncatingTail];
            [l setEditable:NO]; [l setBezeled:NO]; [l setDrawsBackground:NO];
            [doc addSubview:l];
        }
        switch (x->type) {
        case PF_FIELD_TEXTAREA: {
            NSScrollView *tsv = [[[NSScrollView alloc] initWithFrame:
                                     NSMakeRect(FORM_LABEL_W, y, FORM_CTRL_W, h)] autorelease];
            NSTextView *tv = [[[NSTextView alloc] initWithFrame:
                                  NSMakeRect(0, 0, FORM_CTRL_W - 16, h)] autorelease];
            [tsv setHasVerticalScroller:YES];
            [tsv setBorderType:NSBezelBorder];
            [tv setString:ustr(x->value)];
            [tv setRichText:NO];
            [tv setFont:[NSFont systemFontOfSize:12]];
            [tsv setDocumentView:tv];
            ctrl = tsv;
            store = tv;
            break;
        }
        case PF_FIELD_CHECKBOX:
        case PF_FIELD_RADIO: {
            NSButton *b = [[[NSButton alloc] initWithFrame:
                               NSMakeRect(FORM_LABEL_W, y + 4, FORM_CTRL_W, 22)] autorelease];
            [b setButtonType:x->type == PF_FIELD_RADIO ? NSRadioButton : NSSwitchButton];
            [b setTitle:ustr(x->label)];
            [b setState:x->checked ? NSOnState : NSOffState];
            if (x->type == PF_FIELD_RADIO) {
                [[b cell] setRepresentedObject:ustr(x->name)];
                [b setTarget:self];
                [b setAction:@selector(formRadio:)];
            }
            ctrl = store = b;
            break;
        }
        case PF_FIELD_SELECT: {
            NSPopUpButton *pop = [[[NSPopUpButton alloc] initWithFrame:
                                      NSMakeRect(FORM_LABEL_W - 3, y + 1, FORM_CTRL_W + 6, 26)
                                                    pullsDown:NO] autorelease];
            size_t k;
            for (k = 0; k < x->noptions; k++) {
                /* addItemWithTitle: would merge duplicate titles; keep every option */
                [[pop menu] addItemWithTitle:ustr(x->options[k]) action:NULL keyEquivalent:@""];
            }
            if (x->noptions > 0 && x->checked >= 0 && (size_t)x->checked < x->noptions)
                [pop selectItemAtIndex:x->checked];
            ctrl = store = pop;
            break;
        }
        default: {
            NSTextField *t = x->type == PF_FIELD_PASSWORD
                ? [[[NSSecureTextField alloc] initWithFrame:NSZeroRect] autorelease]
                : [[[NSTextField alloc] initWithFrame:NSZeroRect] autorelease];
            [t setFrame:NSMakeRect(FORM_LABEL_W, y + 3, FORM_CTRL_W, 22)];
            [t setStringValue:ustr(x->value)];
            if (x->required) [[t cell] setRepresentedObject:@"required"];
            ctrl = store = t;
            break;
        }
        }
        [doc addSubview:ctrl];
        [formControls addObject:store];
        if (!first && ([store isKindOfClass:[NSTextField class]] ||
                       [store isKindOfClass:[NSTextView class]]))
            first = store;
    }

    if (docH > viewH) {
        sv = [[[NSScrollView alloc] initWithFrame:NSMakeRect(10, 56, W - 20, viewH)] autorelease];
        [sv setHasVerticalScroller:YES];
        [sv setBorderType:NSNoBorder];
        [sv setDrawsBackground:NO];
        [sv setDocumentView:doc];
        [doc scrollPoint:NSMakePoint(0, docH)];   /* start at the top */
        [[p contentView] addSubview:sv];
    } else {
        [doc setFrameOrigin:NSMakePoint(10, 56)];
        [[p contentView] addSubview:doc];
    }

    /* Buttons, right to left: the form's own submit buttons (the first is
     * the default, as Return does in a browser), then Cancel. */
    if (nsubmit == 0) {
        [buttons addObject:[self formPanelButton:@"Submit" tag:FORM_TAG_SUBMIT - 1]];
    } else {
        for (i = 0; i < f->nfields && [buttons count] < 4; i++)
            if (f->fields[i].type == PF_FIELD_SUBMIT)
                [buttons addObject:[self formPanelButton:ustr(f->fields[i].label)
                                                     tag:FORM_TAG_SUBMIT + (int)i]];
    }
    [[buttons objectAtIndex:0] setKeyEquivalent:@"\r"];
    [buttons addObject:[self formPanelButton:@"Cancel" tag:0]];
    [[buttons lastObject] setKeyEquivalent:@"\033"];
    {
        float x = W - 12;
        unsigned b;
        for (b = 0; b < [buttons count]; b++) {
            NSButton *bt = [buttons objectAtIndex:b];
            x -= [bt frame].size.width;
            [bt setFrameOrigin:NSMakePoint(x, 10)];
            [[p contentView] addSubview:bt];
        }
    }

    /* Tab order, top to bottom, wrapping round: chained by hand, since
     * the window's own recalculation misses fields inside a scroll view. */
    {
        NSView *prev = nil, *head = nil;
        unsigned k;
        for (k = 0; k < [formControls count]; k++) {
            id c = [formControls objectAtIndex:k];
            if (![c isKindOfClass:[NSView class]]) continue;
            if (prev) [prev setNextKeyView:c];
            else head = c;
            prev = c;
        }
        if (prev && head) [prev setNextKeyView:head];
    }
    if (first) [p setInitialFirstResponder:first];
    [p center];
    seq = renderSeq;
    modalForm = YES;       /* scripts must not change the page meanwhile */
    rc = [NSApp runModalForWindow:p];
    modalForm = NO;
    [p orderOut:nil];
    if (rc != 0 && seq == renderSeq) [self sendForm:f submit:rc - FORM_TAG_SUBMIT];
    [formControls release];
    formControls = nil;
    [p release];
    [self jsResumeHeld];
}

/* Read the panel's controls back and send the form: through the page's
 * scripts when it has them (see jsSubmitForm), else straight away. */
- (void)sendForm:(const PfForm *)f submit:(int)submitIndex {
    const char **values = (const char **)calloc(f->nfields + 1, sizeof(char *));
    int *checked = (int *)calloc(f->nfields + 1, sizeof(int));
    size_t i;

    if (!values || !checked) goto done;
    for (i = 0; i < f->nfields && i < [formControls count]; i++) {
        id c = [formControls objectAtIndex:i];
        checked[i] = f->fields[i].checked;
        if ([c isKindOfClass:[NSTextView class]])
            values[i] = [[c string] UTF8String];
        else if ([c isKindOfClass:[NSPopUpButton class]])
            checked[i] = (int)[c indexOfSelectedItem];
        else if ([c isKindOfClass:[NSButton class]])
            checked[i] = [c state] == NSOnState;
        else if ([c isKindOfClass:[NSTextField class]])
            values[i] = [[c stringValue] UTF8String];
    }
    if (submitIndex < 0) submitIndex = -1;
    if ([self jsOwnsForm:f])
        [self jsSubmitForm:f values:values checked:checked submit:submitIndex];
    else
        [self sendForm:f values:values checked:checked submit:submitIndex];
done:
    free((void *)values);
    free(checked);
}

/* Encode form f (values/checked override its fields, as for
 * pf_form_encode) and go there. Returns YES if a navigation started. */
- (BOOL)sendForm:(const PfForm *)f values:(const char *const *)values checked:(const int *)checked
          submit:(int)submitIndex {
    size_t cap;
    char action[2048];
    char *body = NULL;
    BOOL went = NO;

    if (![self formAction:f into:action size:sizeof(action)]) goto done;
    for (cap = 16384; cap <= 1048576; cap *= 8) {   /* big textareas need room */
        free(body);
        body = (char *)malloc(cap);
        if (!body) goto done;
        if (pf_form_encode(f, values, checked, submitIndex, body, cap) == 0) break;
    }
    if (cap > 1048576) {
        [self setStatus:@"Form too large to send"];
        goto done;
    }
    viewSource = 0;
    if (f->method == PF_FORM_POST) {
        [self setStatus:@"Sending form..."];
        [self navigateTo:[NSString stringWithUTF8String:action] pushHistory:YES
                    post:[NSData dataWithBytes:body length:strlen(body)]];
        went = YES;
    } else {
        char url[4096];
        if (pf_form_get_url(action, body, url, sizeof(url)) != 0 || strlen(url) >= 2048) {
            [self setStatus:@"Form too long to send as a link"];
            goto done;
        }
        [self navigateTo:[NSString stringWithUTF8String:url] pushHistory:YES];
        went = YES;
    }
done:
    free(body);
    return went;
}

/* ---- Forms on a page that runs scripts ---- */

/* f is from the drawing of the scripted document whose keys js holds. */
- (BOOL)jsOwnsForm:(const PfForm *)f {
    PfScript *s = js;
    return s && s->onMain && !s->inCall && s->keyedSeq == renderSeq && f->key >= 0 &&
           (size_t)f->key < s->nfnodes && pf_node_is(s->fnodes[f->key], "form");
}

static PfNode *js_field_node(PfScript *s, const PfField *x, const char *tag) {
    if (x->key < 0 || (size_t)x->key >= s->nfnodes || !pf_node_is(s->fnodes[x->key], tag))
        return NULL;
    return s->fnodes[x->key];
}

/* The user sent form f: put what they entered into its elements (with
 * input and change events, as typing would), fire the submit through the
 * page's handlers, and if none stopped it send the form as it then is. */
- (void)jsSubmitForm:(const PfForm *)f values:(const char *const *)values
             checked:(const int *)checked submit:(int)submitIndex {
    PfScript *s = js;
    PfNode *form = s->fnodes[f->key], *submitter = NULL, *n;
    size_t i;
    int go;

    s->inCall++;
    for (i = 0; !s->dead && i < f->nfields; i++) {
        const PfField *x = &f->fields[i];
        const char *v = values ? values[i] : NULL;
        int changed = 0;
        n = NULL;
        switch (x->type) {
        case PF_FIELD_HIDDEN:
        case PF_FIELD_SUBMIT:
            break;
        case PF_FIELD_TEXTAREA:
            if (v && (n = js_field_node(s, x, "textarea"))) {
                char *old = pf_node_text_content(n, NULL);
                changed = !old || strcmp(old, v) != 0;
                pf_free(old);
                if (changed) pf_node_set_text_content(n, v, strlen(v));
            }
            break;
        case PF_FIELD_CHECKBOX:
        case PF_FIELD_RADIO:
            if (checked && (n = js_field_node(s, x, "input")) &&
                !checked[i] != !pf_attr_has(n, "checked")) {
                if (checked[i]) pf_attr_set(n, "checked", "", 0);
                else pf_attr_remove(n, "checked");
                changed = 1;
            }
            break;
        case PF_FIELD_SELECT:
            /* the k-th option the renderer listed: the enabled ones, in order */
            if (checked && (n = js_field_node(s, x, "select"))) {
                PfNodeList *opts = NULL;
                size_t j, at = 0;
                if (pf_node_query_selector_all(n, "option", &opts) == PF_DOM_OK && opts) {
                    for (j = 0; j < opts->count; j++) {
                        PfNode *o = opts->items[j];
                        int want;
                        if (pf_attr_has(o, "disabled")) continue;
                        want = (int)at++ == checked[i];
                        if (want != pf_attr_has(o, "selected")) {
                            if (want) pf_attr_set(o, "selected", "", 0);
                            else pf_attr_remove(o, "selected");
                            changed = 1;
                        }
                    }
                    pf_nodelist_free(opts);
                }
            }
            break;
        default:   /* text-like inputs */
            if (v && (n = js_field_node(s, x, "input"))) {
                size_t ol;
                const char *old = pf_attr_get(n, "value", &ol);
                changed = !old || ol != strlen(v) || memcmp(old, v, ol) != 0;
                if (changed) pf_attr_set(n, "value", v, strlen(v));
            }
            break;
        }
        if (changed) {
            pf_jsdom_dispatch(s->page, n, "input", PF_JSDOM_EV_BUBBLES);
            if (!s->dead)
                pf_jsdom_dispatch(s->page, n, "change", PF_JSDOM_EV_BUBBLES);
        }
    }
    if (!s->dead && submitIndex >= 0 && (size_t)submitIndex < f->nfields) {
        const PfField *x = &f->fields[submitIndex];
        if (!(submitter = js_field_node(s, x, "input")))
            submitter = js_field_node(s, x, "button");
    }
    /* f belongs to formPage: nothing below may use it (a script can end
       the page) */
    f = NULL;
    go = 0;
    if (!s->dead)
        go = submitter ? pf_jsdom_click(s->page, submitter) : pf_jsdom_submit(s->page, form);
    s->inCall--;
    if (s->dead) { [self jsFree:s]; return; }
    if ([self jsAfterCall]) return;            /* the scripts went somewhere */
    if (!go) {
        [self setStatus:@"Not sent: the page stopped this form (it may say why)"];
        return;
    }
    [self jsSendFormNode:form submitter:submitter];
}

/* Send a form element as it is in the document now (no script runs).
 * Returns YES if a navigation started. */
- (BOOL)jsSendFormNode:(PfNode *)form submitter:(PfNode *)submitter {
    PfNode **nodes = NULL;
    size_t nn = 0, len = 0, k;
    int key = -1;
    BOOL went;
    char *html = js_keyed_html(form, &nodes, &nn, &len);
    if (!html) {
        [self setStatus:@"Out of memory sending the form"];
        return NO;
    }
    for (k = 0; submitter && k < nn; k++)
        if (nodes[k] == submitter) { key = (int)k; break; }
    free(nodes);
    went = [self sendFormHTML:html length:len submitterKey:key];
    pf_free(html);
    return went;
}

/* Send a form given as the HTML of its element (from js_keyed_html, so
 * the form is key 0 and the submitter has key 'key', or -1 for none).
 * Returns YES if a navigation started. */
- (BOOL)sendFormHTML:(const char *)html length:(size_t)len submitterKey:(int)key {
    PfPage *pg = pf_render_page_opts(html, len, 0);
    const PfForm *f = NULL;
    size_t i;
    int idx = -1;
    BOOL went = NO;
    if (pg)
        for (i = 0; i < pg->nforms && !f; i++)
            if (pg->forms[i].key == 0) f = &pg->forms[i];
    if (!f) [self setStatus:@"Could not read the form the page sent"];
    else if (f->unsupported) [self setStatus:@"This form uploads files, which PocketFox cannot send"];
    else {
        for (i = 0; key >= 0 && i < f->nfields; i++)
            if (f->fields[i].type == PF_FIELD_SUBMIT && f->fields[i].key == key) idx = (int)i;
        went = [self sendForm:f values:NULL checked:NULL submit:idx];
    }
    pf_page_free(pg);
    return went;
}

/* Network results held while a form panel was up: hand them over now. */
- (void)jsResumeHeld {
    PfScript *s = js;
    NSMutableArray *held;
    unsigned i;
    if (!s || !s->onMain || s->inCall || !s->early) return;
    held = s->early;
    s->early = nil;
    s->inCall++;
    for (i = 0; i < [held count]; i++)
        [self jsDeliver:(PfNetJob *)[[held objectAtIndex:i] pointerValue]];
    [held release];
    pf_jsdom_pump(s->page);
    s->inCall--;
    if (s->dead) { [self jsFree:s]; return; }
    [self jsAfterCall];
}

/* ---- Tap-to-load images ---- */

- (void)loadImage:(NSString *)linkValue {
    PfImageJob *job = (PfImageJob *)calloc(1, sizeof(PfImageJob));
    const char *lv = [linkValue UTF8String];
    float width = [[contentView textContainer] containerSize].width;
    if (!job || !lv || strlen(lv) >= sizeof(job->link)) { free(job); return; }
    strcpy(job->link, lv);
    snprintf(job->url, sizeof(job->url), "%s", lv + strlen(PF_HREF_IMAGE));
    job->gen = loadGen;
    job->rseq = renderSeq;
    /* Never decode more pixels than the window can show (and at most 640):
     * a 4000x3000 photo would be 48 MB of RAM at full size. */
    job->maxpx = (int)(width - 30);
    if (job->maxpx > 640) job->maxpx = 640;
    if (job->maxpx < 64) job->maxpx = 64;
    [self setStatus:@"Loading image..."];
    [NSThread detachNewThreadSelector:@selector(imageThread:) toTarget:self
                           withObject:[NSValue valueWithPointer:job]];
}

/* Fetch and decode one image job (background thread). Sets job->rgba,
 * w, h, or job->error. */
static void fetch_and_decode(PfImageJob *job) {
    HttpResponse *r = http_fetch_opts(job->url, 5, &job->cancel,
                                      PF_FETCH_NO_COOKIES | PF_FETCH_IMAGE);
    if (!r || r->status_code != 200 || !r->body_len) {
        snprintf(job->error, sizeof(job->error), "Image failed: %s",
                 r && r->error[0] ? r->error : r ? "server said no" : "out of memory");
    } else {
        CFDataRef data = CFDataCreate(NULL, (const UInt8 *)r->body, (CFIndex)r->body_len);
        CGImageSourceRef src = data ? CGImageSourceCreateWithData(data, NULL) : NULL;
        CGImageRef img = NULL;
        job->bytes = r->body_len;
        if (src && CGImageSourceGetCount(src) > 0) {
            /* Decode straight to display size: for JPEG, ImageIO scales
             * during decoding, far cheaper than decoding full size. */
            int maxpx = job->maxpx;
            CFNumberRef max = CFNumberCreate(NULL, kCFNumberIntType, &maxpx);
            const void *keys[3] = { kCGImageSourceCreateThumbnailFromImageAlways,
                                    kCGImageSourceThumbnailMaxPixelSize,
                                    kCGImageSourceCreateThumbnailWithTransform };
            const void *vals[3] = { kCFBooleanTrue, max, kCFBooleanTrue };
            CFDictionaryRef opts = CFDictionaryCreate(NULL, keys, vals, 3,
                                       &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CFDictionaryRef props = CGImageSourceCopyPropertiesAtIndex(src, 0, NULL);
            if (props) {
                CFNumberRef pw = CFDictionaryGetValue(props, kCGImagePropertyPixelWidth);
                CFNumberRef ph = CFDictionaryGetValue(props, kCGImagePropertyPixelHeight);
                if (pw) CFNumberGetValue(pw, kCFNumberIntType, &job->srcw);
                if (ph) CFNumberGetValue(ph, kCFNumberIntType, &job->srch);
                CFRelease(props);
            }
            /* never enlarge: small GIFs stay pixel-exact */
            if (job->srcw > 0 && job->srch > 0 && maxpx >= job->srcw && maxpx >= job->srch)
                img = CGImageSourceCreateImageAtIndex(src, 0, NULL);
            else
                img = CGImageSourceCreateThumbnailAtIndex(src, 0, opts);
            CFRelease(opts);
            CFRelease(max);
        }
        if (img) {
            int w = (int)CGImageGetWidth(img), h = (int)CGImageGetHeight(img);
            CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
            job->rgba = (w > 0 && h > 0 && w <= 4096 && h <= 4096)
                        ? (unsigned char *)calloc((size_t)w * h, 4) : NULL;
            if (job->rgba) {
                CGContextRef ctx = CGBitmapContextCreate(job->rgba, w, h, 8, (size_t)w * 4, cs,
                                                         kCGImageAlphaPremultipliedLast);
                if (ctx) {
                    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), img);
                    CGContextRelease(ctx);
                    job->w = w;
                    job->h = h;
                } else {
                    free(job->rgba);
                    job->rgba = NULL;
                }
            }
            CGColorSpaceRelease(cs);
            CGImageRelease(img);
        }
        if (!job->rgba)
            snprintf(job->error, sizeof(job->error),
                     "This Mac cannot decode that image (%s)", r->content_type);
        if (src) CFRelease(src);
        if (data) CFRelease(data);
    }
    http_response_free(r);
}

/* The decoded pixels as an NSImage of w x h points (nil on failure). */
static NSImage *job_image(PfImageJob *job, float w, float h) {
    NSBitmapImageRep *rep;
    NSImage *img = nil;
    if (!job->rgba) return nil;
    rep = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL pixelsWide:job->w pixelsHigh:job->h
                   bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO
                  colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:job->w * 4
                    bitsPerPixel:32];
    if (rep && [rep bitmapData]) {
        memcpy([rep bitmapData], job->rgba, (size_t)job->w * job->h * 4);
        [rep setSize:NSMakeSize(w, h)];
        img = [[[NSImage alloc] initWithSize:NSMakeSize(w, h)] autorelease];
        [img addRepresentation:rep];
    }
    [rep release];
    return img;
}

- (void)imageThread:(NSValue *)v {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    fetch_and_decode((PfImageJob *)[v pointerValue]);
    [self performSelectorOnMainThread:@selector(imageDone:) withObject:v waitUntilDone:NO];
    [pool release];
}

/* ---- Classic layout: the page's images, loaded by themselves ---- */

#define LAYOUT_IMAGE_BYTES (8 * 1024 * 1024)   /* per page; the rest keep their blank box */

/* One thread per page, one image after another: they usually come from
 * the same server, so the kept-alive connection serves them all. */
- (void)layoutImagesThread:(NSArray *)jobs {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    unsigned i;
    size_t total = 0;
    for (i = 0; i < [jobs count]; i++) {
        NSValue *v = [jobs objectAtIndex:i];
        PfImageJob *job = (PfImageJob *)[v pointerValue];
        if (job->gen != loadGen || job->rseq != renderSeq ||
            total >= LAYOUT_IMAGE_BYTES) {   /* page gone (or redrawn), or enough */
            job->gen = -1;
        } else {
            fetch_and_decode(job);
            total += job->bytes;
        }
        [self performSelectorOnMainThread:@selector(layoutImageDone:) withObject:v
                            waitUntilDone:NO];
    }
    [pool release];
}

- (void)layoutImageDone:(NSValue *)v {
    PfImageJob *job = (PfImageJob *)[v pointerValue];
    if (job->gen == loadGen && job->rseq == renderSeq && job->rgba) {
        float w = job->dispw > 0 ? job->dispw : job->w;
        float h = job->disph > 0 ? job->disph : job->h;
        if (job->dispw > 0 && job->disph <= 0) h = job->h * w / job->w;   /* keep the shape */
        if (job->disph > 0 && job->dispw <= 0) w = job->w * h / job->h;
        NSImage *img = job->background ? job_image(job, job->w, job->h) : job_image(job, w, h);
        if (img && job->background)
            [contentView setBackgroundColor:[NSColor colorWithPatternImage:img]];
        else if (img)
            pf_layout_set_image([contentView textStorage], job->pos, img);
        /* kept for redraws of a scripted page */
        if (img && js) {
            if (!imgCache) imgCache = [[NSMutableDictionary alloc] init];
            [imgCache setObject:img forKey:[NSString stringWithFormat:@"%d %d %d %s",
                                    job->background, job->dispw, job->disph, job->url]];
        }
    }
    free(job->rgba);
    free(job);
}

/* Queue the images pf_layout_apply() found, plus the body background. */
- (void)loadLayoutImages:(NSArray *)found background:(const char *)bg base:(const char *)base {
    NSMutableArray *jobs = [NSMutableArray array];
    float width = [[contentView textContainer] containerSize].width;
    unsigned i;
    for (i = 0; i <= [found count]; i++) {
        PfImageJob *job;
        char abs[2048];
        const char *src;
        if (i < [found count]) src = [[[found objectAtIndex:i] objectForKey:@"src"] UTF8String];
        else src = bg;   /* the background goes last: the pictures matter more */
        if (!src || !src[0] || pf_resolve_url(base, src, abs, sizeof(abs)) != PF_URL_OK) continue;
        {   /* drawn before (a scripted page's redraw): no need to fetch it again */
            NSDictionary *d = i < [found count] ? [found objectAtIndex:i] : nil;
            NSImage *img = [imgCache objectForKey:[NSString stringWithFormat:@"%d %d %d %s",
                                d == nil, [[d objectForKey:@"w"] intValue],
                                [[d objectForKey:@"h"] intValue], abs]];
            if (img && !d) {
                [contentView setBackgroundColor:[NSColor colorWithPatternImage:img]];
                continue;
            }
            if (img) {
                pf_layout_set_image([contentView textStorage],
                                    [[d objectForKey:@"pos"] unsignedLongValue], img);
                continue;
            }
        }
        job = (PfImageJob *)calloc(1, sizeof(PfImageJob));
        if (!job) break;
        snprintf(job->url, sizeof(job->url), "%s", abs);
        job->gen = loadGen;
        job->rseq = renderSeq;
        if (i < [found count]) {
            NSDictionary *d = [found objectAtIndex:i];
            job->pos = [[d objectForKey:@"pos"] unsignedLongValue];
            job->dispw = [[d objectForKey:@"w"] intValue];
            job->disph = [[d objectForKey:@"h"] intValue];
            job->maxpx = job->dispw > job->disph ? job->dispw : job->disph;
            if (job->maxpx <= 0) job->maxpx = (int)(width - 30);
            if (job->maxpx > 1024) job->maxpx = 1024;
            if (job->maxpx < 16) job->maxpx = 16;
        } else {
            job->background = 1;
            job->maxpx = 1024;
        }
        [jobs addObject:[NSValue valueWithPointer:job]];
    }
    if ([jobs count])
        [NSThread detachNewThreadSelector:@selector(layoutImagesThread:) toTarget:self
                               withObject:jobs];
}

- (void)imageDone:(NSValue *)v {
    PfImageJob *job = (PfImageJob *)[v pointerValue];
    NSTextStorage *ts = [contentView textStorage];
    NSString *link = [NSString stringWithUTF8String:job->link];
    NSRange found = NSMakeRange(NSNotFound, 0);

    if (job->gen == loadGen && job->rseq == renderSeq && link) {
        /* Find the placeholder again (only the page it was on, unchanged). */
        unsigned i = 0, n = [ts length];
        while (i < n) {
            NSRange r;
            id val = [ts attribute:NSLinkAttributeName atIndex:i effectiveRange:&r];
            if (val && [[val description] isEqualToString:link]) { found = r; break; }
            i = NSMaxRange(r);
        }
    }
    if (found.location != NSNotFound && job->rgba) {
        NSImage *img = job_image(job, job->w, job->h);
        if (img) {
            NSTextAttachmentCell *cell = [[NSTextAttachmentCell alloc] initImageCell:img];
            NSTextAttachment *att = [[NSTextAttachment alloc] init];
            [att setAttachmentCell:cell];
            [ts replaceCharactersInRange:found
                    withAttributedString:[NSAttributedString attributedStringWithAttachment:att]];
            [self setStatus:[NSString stringWithFormat:@"Image %dx%d, %@, shown at %dx%d",
                             job->srcw, job->srch, kb(job->bytes), job->w, job->h]];
            [cell release];
            [att release];
        }
    } else if (job->error[0] && job->gen == loadGen) {
        [self setStatus:[NSString stringWithUTF8String:job->error]];
    }
    free(job->rgba);
    free(job);
}

- (void)goAction:(id)sender {
    NSString *urlString;
    if (currentLoad && sender == goBtn && !RETRO) {   /* the button reads "Stop" */
        [self stopAction:sender];
        return;
    }
    urlString = [urlField stringValue];
    if ([urlString length] == 0) return;
    {   /* words are a search; a host gets https:// */
        char target[2048];
        const char *typed = [urlString UTF8String];
        if (!typed || pf_url_bar(typed, target, sizeof(target)) < 0) {
            [self setStatus:@"URL too long"];
            return;
        }
        urlString = [NSString stringWithUTF8String:target];
        if (!urlString) return;
    }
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

/* Bookmark the page that is showing (not whatever is typed in the URL bar). */
- (void)addBookmarkAction:(id)sender {
    int r;
    if (!pageURL[0]) { [self setStatus:@"No page to bookmark"]; return; }
    r = bookmarks_add(&g_bookmarks, pageURL, pageTitle);
    [PfBrowser refreshAllBookmarkMenus];
    [self setStatus:r > 0 ? @"Bookmark added" : r == 0 ? @"Already bookmarked"
                          : @"Bookmarks full (50)"];
}

- (void)removeBookmarkAction:(id)sender {
    if (pageURL[0] && bookmarks_remove(&g_bookmarks, pageURL)) {
        [PfBrowser refreshAllBookmarkMenus];
        [self setStatus:@"Bookmark removed"];
    } else {
        [self setStatus:@"This page is not bookmarked"];
    }
}

- (void)bookmarkSelected:(id)sender {
    int idx = (int)[[bookmarkMenu selectedItem] tag];
    if (idx >= 0 && idx < g_bookmarks.count) {
        NSString *url = [NSString stringWithUTF8String:g_bookmarks.urls[idx]];
        viewSource = 0;
        [self navigateTo:url pushHistory:YES];
    }
}

- (void)viewSourceAction:(id)sender {
    viewSource = !viewSource;
    /* Show the loaded page again, as source or rendered (from the cache) */
    if (pageURL[0]) [self navigateTo:[NSString stringWithUTF8String:pageURL] pushHistory:NO];
}

/* Show the current page again (from the page cache) after a display
 * setting changes. Uses the loaded page, not what is typed in the URL bar. */
/* Reload: fetch the page again (not from the page cache). */
- (void)reloadAction:(id)sender {
    if (!pageURL[0]) return;
    viewSource = 0;
    skipCache = YES;
    [self navigateTo:[NSString stringWithUTF8String:pageURL] pushHistory:NO];
    skipCache = NO;
}

/* ---- URL bar completion from History ---- */

- (void)controlTextDidBeginEditing:(NSNotification *)n {
    typedLen = 0;
}

/* While typing in the URL bar, fill in the rest of a matching History URL
 * and select the added part: typing on replaces it, Return accepts it.
 * Deleting (Backspace removes the selection first) completes nothing. */
- (void)controlTextDidChange:(NSNotification *)n {
    NSText *ed;
    NSString *typed, *done;
    NSRange sel;
    const char *t;
    char out[2048];
    unsigned len;
    if ([n object] != urlField) return;
    ed = [[n userInfo] objectForKey:@"NSFieldEditor"];
    if (!ed) return;
    typed = [ed string];
    len = (unsigned)[typed length];
    sel = [ed selectedRange];
    if (len <= typedLen || sel.location != len || sel.length != 0) {
        typedLen = len;   /* deleting, or editing in the middle */
        return;
    }
    typedLen = len;
    t = [typed UTF8String];
    if (!t || !pf_history_complete(t, out, sizeof(out))) return;
    done = [NSString stringWithUTF8String:out];
    if (!done || [done length] <= len) return;
    [ed setString:done];
    [ed setSelectedRange:NSMakeRange(len, [done length] - len)];
}

/* The logo opens the Elyan Labs site in this window. */
- (void)logoAction:(id)sender {
    viewSource = 0;
    [self navigateTo:@"https://elyanlabs.ai/" pushHistory:YES];
}

/* Home: back to the start page. Any load in progress is dropped. */
- (void)homeAction:(id)sender {
    if (currentLoad) {
        currentLoad->cancel = 1;
        currentLoad = NULL;
    }
    loadGen++;
    [self setLoading:NO];
    pageURL[0] = '\0';
    pageTitle[0] = '\0';
    pf_page_free(formPage);
    formPage = NULL;
    [urlField setStringValue:@""];
    [window setTitle:@"PocketFox"];
    [self showWelcome];
    [self setStatus:@"Ready"];
    [window makeFirstResponder:urlField];
}

- (void)rerender {
    NSString *u = pageURL[0] ? [NSString stringWithUTF8String:pageURL] : nil;
    if (!viewSource && u) [self navigateTo:u pushHistory:NO];
}

/* Cmd-L: focus the URL bar with its text selected, ready to type over. */
- (void)openLocationAction:(id)sender {
    [window makeFirstResponder:urlField];
    [urlField selectText:sender];
}

/* ============================================
 * JavaScript (see PfScript above)
 * ============================================ */

static NSString *js_str(const char *c) {
    NSString *s = c ? [NSString stringWithUTF8String:c] : nil;
    return s ? s : @"";
}

/* "scheme://host[:port]" of an http(s) URL, port only when not the default:
 * the same form pocketfox_jsdom gives as a request's origin. */
static int js_origin(const char *url, char *out, size_t outsz) {
    PfURL u;
    int https;
    if (!pf_parse_url(url, &u)) return -1;
    https = strcmp(u.scheme, "https") == 0;
    if (!https && strcmp(u.scheme, "http") != 0) return -1;
    if (u.port == (https ? 443 : 80) || u.port <= 0)
        snprintf(out, outsz, "%s://%s", u.scheme, u.host);
    else
        snprintf(out, outsz, "%s://%s:%d", u.scheme, u.host, u.port);
    return 0;
}

/* charset=... from a Content-Type value, or "" */
static void js_charset(const char *ct, char *out, size_t outsz) {
    const char *p;
    size_t n = 0;
    out[0] = '\0';
    for (p = ct; p && *p; p++) {
        if (strncasecmp(p, "charset=", 8) == 0) {
            p += 8;
            if (*p == '"') p++;
            while (p[n] && p[n] != '"' && p[n] != ';' && p[n] != ' ' && n + 1 < outsz) n++;
            memcpy(out, p, n);
            out[n] = '\0';
            return;
        }
    }
}

/* -- host callbacks: on the loader thread while the scripts first run, on
 *    the main thread after that. Requests that change the window are only
 *    recorded here, and acted on after the pf_jsdom_* call (jsAfterCall). */

static void js_console(void *ctx, int level, const char *msg, size_t len) {
    PfScript *s = (PfScript *)ctx;
    if (level == PF_JS_CONSOLE_ERROR) s->errors++;
    if (level == PF_JS_CONSOLE_ERROR || level == PF_JS_CONSOLE_WARN)
        fprintf(stderr, "PocketFox [%s] %.*s\n", s->base, (int)(len > 400 ? 400 : len), msg);
}

static int js_fetch_script(void *ctx, const char *url, char **data, size_t *len) {
    PfScript *s = (PfScript *)ctx;
    HttpResponse *r;
    if (s->cancel) return -1;
    r = http_fetch_opts(url, 5, &s->cancel, 0);
    if (!r || r->status_code < 200 || r->status_code >= 300 || r->truncated || !r->body) {
        http_response_free(r);
        return -1;
    }
    *data = (char *)malloc(r->body_len + 1);
    if (!*data) { http_response_free(r); return -1; }
    memcpy(*data, r->body, r->body_len);
    (*data)[r->body_len] = '\0';
    *len = r->body_len;
    http_response_free(r);
    return 0;
}

static void js_release(void *ctx, char *data) {
    (void)ctx;
    free(data);
}

static void js_net_request(void *ctx, int id, const PfJsdomRequest *req) {
    PfScript *s = (PfScript *)ctx;
    NSAutoreleasePool *pool;
    PfNetJob *j;
    const char *h;
    int post = strcmp(req->method, "POST") == 0;
    if (!post && strcmp(req->method, "GET") != 0 && strcmp(req->method, "HEAD") != 0) {
        pf_jsdom_net_done(s->page, id, 0, NULL, NULL, 0, "PocketFox can only send GET and POST requests");
        return;
    }
    j = (PfNetJob *)calloc(1, sizeof(PfNetJob));
    if (!j || strlen(req->url) >= sizeof(j->url) ||
        (post && req->body_len && !(j->body = (char *)malloc(req->body_len)))) {
        if (j) free(j);
        pf_jsdom_net_done(s->page, id, 0, NULL, NULL, 0, "request too large");
        return;
    }
    j->serial = s->serial;
    j->id = id;
    j->post = post;
    j->same_origin = req->same_origin;
    strcpy(j->url, req->url);
    snprintf(j->origin, sizeof(j->origin), "%s", req->origin);
    if (post && req->body_len) {
        memcpy(j->body, req->body, req->body_len);
        j->body_len = req->body_len;
    }
    /* the script's Content-Type; the other headers it set are not sent */
    snprintf(j->ctype, sizeof(j->ctype), "text/plain;charset=UTF-8");
    for (h = req->headers; h && *h; ) {
        const char *e = strstr(h, "\r\n");
        size_t n = e ? (size_t)(e - h) : strlen(h);
        if (n > 13 && strncasecmp(h, "content-type:", 13) == 0) {
            const char *v = h + 13;
            while (*v == ' ') v++;
            n -= (size_t)(v - h);
            if (n < sizeof(j->ctype)) { memcpy(j->ctype, v, n); j->ctype[n] = '\0'; }
        }
        h = e ? e + 2 : h + n;
    }
    pool = [[NSAutoreleasePool alloc] init];
    [s->b performSelectorOnMainThread:@selector(jsStartNet:)
                           withObject:[NSValue valueWithPointer:j] waitUntilDone:NO];
    [pool release];
}

static void js_net_cancel(void *ctx, int id) {
    PfScript *s = (PfScript *)ctx;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [s->b performSelectorOnMainThread:@selector(jsCancelNet:)
                           withObject:[NSArray arrayWithObjects:[NSNumber numberWithInt:s->serial],
                                          [NSNumber numberWithInt:id], nil]
                        waitUntilDone:NO];
    [pool release];
}

static void js_navigate(void *ctx, const char *url, int replace) {
    PfScript *s = (PfScript *)ctx;
    free(s->navURL);
    s->navURL = strdup(url);
    s->navReplace = replace;
}

static void js_history_go(void *ctx, int delta) {
    ((PfScript *)ctx)->histDelta = delta;
}

/* Serialize root with every form and form control in it carrying
 * data-pocketfox-key = its index in *nodes_out (malloc'd), so the forms the
 * renderer reads from the HTML can be traced back to their elements. The
 * attributes are put back as they were before this returns: scripts never
 * see them. NULL on allocation failure. */
static char *js_keyed_html(PfNode *root, PfNode ***nodes_out, size_t *n_out, size_t *len_out) {
    PfNode *n, **nodes = NULL;
    char **saved = NULL, *html = NULL;
    size_t cnt = 0, cap = 0, k;
    int ok = 1;
    for (n = root; n; ) {
        PfNode *next;
        if (pf_node_type(n) == PF_NODE_ELEMENT &&
            (pf_node_is(n, "form") || pf_node_is(n, "input") || pf_node_is(n, "select") ||
             pf_node_is(n, "textarea") || pf_node_is(n, "button"))) {
            char id[24];
            size_t ol;
            const char *old = pf_attr_get(n, PF_KEY_ATTR, &ol);
            if (cnt == cap) {
                size_t nc = cap ? cap * 2 : 32;
                PfNode **nn = (PfNode **)realloc(nodes, nc * sizeof(PfNode *));
                char **ns = nn ? (char **)realloc(saved, nc * sizeof(char *)) : NULL;
                if (nn) nodes = nn;
                if (ns) { saved = ns; cap = nc; }
            }
            if (cnt == cap || cnt >= 1000000) { ok = 0; break; }
            saved[cnt] = NULL;
            if (old) {
                if (!(saved[cnt] = (char *)malloc(ol + 1))) { ok = 0; break; }
                memcpy(saved[cnt], old, ol);
                saved[cnt][ol] = '\0';
            }
            snprintf(id, sizeof(id), "%lu", (unsigned long)cnt);
            if (pf_attr_set(n, PF_KEY_ATTR, id, strlen(id)) != PF_DOM_OK) {
                free(saved[cnt]);
                ok = 0;
                break;
            }
            nodes[cnt++] = n;
        }
        if ((next = pf_node_first_child(n)) != NULL) { n = next; continue; }
        while (n && n != root && !pf_node_next_sibling(n)) n = pf_node_parent(n);
        n = (n && n != root) ? pf_node_next_sibling(n) : NULL;
    }
    if (ok) html = pf_node_outer_html(root, len_out);
    for (k = 0; k < cnt; k++) {
        if (saved[k]) pf_attr_set(nodes[k], PF_KEY_ATTR, saved[k], strlen(saved[k]));
        else pf_attr_remove(nodes[k], PF_KEY_ATTR);
        free(saved[k]);
    }
    free(saved);
    if (!html) { free(nodes); return NULL; }
    *nodes_out = nodes;
    *n_out = cnt;
    return html;
}

/* form.submit(), requestSubmit(), a scripted click on a submit button:
 * recorded only (the tree must not change inside a callback); jsAfterCall
 * sends the form as it is when the call ends. */
static void js_submit(void *ctx, PfNode *form, PfNode *submitter) {
    PfScript *s = (PfScript *)ctx;
    s->subForm = form;
    s->subButton = submitter;
}

static void js_changed(void *ctx) {
    ((PfScript *)ctx)->dirty = 1;
}

/* alert/confirm/prompt: shown by the main thread. A page gets a few; after
 * that they are answered without asking (like "prevent more dialogs"). */
#define JS_MAX_DIALOGS 5
static NSMutableDictionary *js_dialog(PfScript *s, NSString *kind, const char *msg, const char *def) {
    NSMutableDictionary *d;
    if (s->cancel || ++s->dialogs > JS_MAX_DIALOGS) return nil;
    d = [NSMutableDictionary dictionaryWithObjectsAndKeys:kind, @"kind", js_str(msg), @"msg",
                                                         js_str(def), @"def", nil];
    [s->b performSelectorOnMainThread:@selector(jsDialog:) withObject:d waitUntilDone:YES];
    return d;
}

static void js_alert(void *ctx, const char *msg) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    js_dialog((PfScript *)ctx, @"alert", msg, NULL);
    [pool release];
}

static int js_confirm(void *ctx, const char *msg) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSMutableDictionary *d = js_dialog((PfScript *)ctx, @"confirm", msg, NULL);
    int ok = d && [[d objectForKey:@"result"] boolValue];
    [pool release];
    return ok;
}

static const char *js_prompt(void *ctx, const char *msg, const char *def) {
    PfScript *s = (PfScript *)ctx;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSMutableDictionary *d = js_dialog(s, @"prompt", msg, def);
    NSString *r = [d objectForKey:@"result"];
    free(s->prompt);
    s->prompt = (r && [r UTF8String]) ? strdup([r UTF8String]) : NULL;
    [pool release];
    return s->prompt;
}

static pthread_mutex_t js_new_lock = PTHREAD_MUTEX_INITIALIZER;

/* Start the scripts of the page just drawn, if it has any. */
- (void)jsStart:(HttpResponse *)resp {
    PfScript *s;
    NSRect fr = [contentView frame];
    if (!g_runJS || viewSource || lastScripts == 0 || !resp->body) return;
    s = (PfScript *)calloc(1, sizeof(PfScript));
    if (!s || !(s->html = (char *)malloc(resp->body_len + 1))) { free(s); return; }
    memcpy(s->html, resp->body, resp->body_len);
    s->html[resp->body_len] = '\0';
    s->html_len = resp->body_len;
    s->b = self;
    s->serial = ++jsSerial;
    snprintf(s->base, sizeof(s->base), "%s", resp->final_url);
    js_charset(resp->content_type, s->charset, sizeof(s->charset));
    s->vw = (int)fr.size.width;
    s->vh = (int)[[scrollView contentView] bounds].size.height;
    js = s;
    [NSThread detachNewThreadSelector:@selector(jsThread:) toTarget:self
                           withObject:[NSValue valueWithPointer:s]];
}

/* Loader thread: parse, attach the bindings, run the scripts. Nothing else
 * touches the page meanwhile; the main thread only sets s->cancel. */
- (void)jsThread:(NSValue *)v {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    PfScript *s = (PfScript *)[v pointerValue];
    PfJsdomConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_ms = 3000;      /* one script, timer or event: then it is stopped */
    cfg.user_agent = "PocketFox/3.0 (Macintosh; PPC Mac OS X)";
    cfg.viewport_w = s->vw;
    cfg.viewport_h = s->vh;
    cfg.host.ctx = s;
    cfg.host.console = js_console;
    cfg.host.fetch_script = js_fetch_script;
    cfg.host.release = js_release;
    cfg.host.net_request = js_net_request;
    cfg.host.net_cancel = js_net_cancel;
    cfg.host.navigate = js_navigate;
    cfg.host.history_go = js_history_go;
    cfg.host.submit = js_submit;
    cfg.host.alert = js_alert;
    cfg.host.confirm = js_confirm;
    cfg.host.prompt = js_prompt;
    cfg.host.changed = js_changed;
    /* document.cookie and localStorage persistence: not yet (the cookie
     * store cannot tell HttpOnly cookies apart, so scripts get none). */
    if (!s->cancel)
        s->doc = pf_dom_parse_ex(s->html, s->html_len, s->charset[0] ? s->charset : NULL,
                                 PF_DOM_PARSE_SCRIPTING);
    free(s->html);
    s->html = NULL;
    if (s->doc && !s->cancel) {
        pthread_mutex_lock(&js_new_lock);   /* first page compiles a shared cache */
        s->page = pf_jsdom_new(s->doc, s->base, &cfg);
        pthread_mutex_unlock(&js_new_lock);
    }
    if (s->page && !s->cancel) s->ran = pf_jsdom_run_scripts(s->page);
    [self performSelectorOnMainThread:@selector(jsScriptsDone:) withObject:v waitUntilDone:NO];
    [pool release];
}

/* Main thread: the page is ours now. */
- (void)jsScriptsDone:(NSValue *)v {
    PfScript *s = (PfScript *)[v pointerValue];
    unsigned i;
    if (s != js) {          /* the window moved on while the scripts ran */
        [self jsFree:s];
        return;
    }
    s->onMain = 1;
    if (!s->page) {
        [self jsTeardown];
        [self setStatus:@"Could not run this page's scripts (out of memory)"];
        return;
    }
    s->inCall++;
    for (i = 0; i < [s->early count]; i++)
        [self jsDeliver:(PfNetJob *)[[s->early objectAtIndex:i] pointerValue]];
    [s->early release];
    s->early = nil;
    s->inCall--;
    {
        NSString *st = [statusBar stringValue];
        NSRange r = [st rangeOfString:@" | running scripts..."];
        if (r.location != NSNotFound) st = [st substringToIndex:r.location];
        st = [st stringByAppendingFormat:@" | %d script%s", s->ran, s->ran == 1 ? "" : "s"];
        if (s->errors) st = [st stringByAppendingFormat:@" (%lu error%s)", s->errors,
                                                        s->errors == 1 ? "" : "s"];
        [self setStatus:st];
    }
    /* A page detected as needing JavaScript is drawn again even if nothing
     * changed, to replace its "Running..." note. */
    if (lastDetStyle == PF_STYLE_SCRIPT) s->dirty = 1;
    /* So is a page with forms: drawn from the document, its forms carry
     * keys, and sending one goes through the page's own handlers. */
    if (formPage) s->dirty = 1;
    [self jsAfterCall];
}

/* After every pf_jsdom_* call on the main thread: act on what the scripts
 * asked for, schedule a redraw, re-arm the timer. Returns YES if the
 * scripts started a navigation. */
- (BOOL)jsAfterCall {
    PfScript *s = js;
    NSString *nav = nil;
    int replace, delta;
    PfNode *subForm, *subButton;
    if (!s || !s->onMain || s->inCall) return NO;
    /* Take every request first: navigating can show a cached page at once,
     * which tears this page down (s is freed). */
    if (s->navURL) nav = js_str(s->navURL);
    replace = s->navReplace;
    delta = s->histDelta;
    free(s->navURL);
    s->navURL = NULL;
    s->histDelta = 0;
    subForm = s->subForm;
    subButton = s->subButton;
    s->subForm = s->subButton = NULL;
    if (subForm) {      /* a form sent by script goes first */
        if ([self jsSendFormNode:subForm submitter:subButton]) {
            [self jsArmTimer];   /* in case the page stays (download, Stop) */
            return YES;
        }
    }
    /* After a navigation the page may yet stay (a download, Stop, no
     * history to go back to): keep its timers going. If it went, js is
     * already the next page (or NULL) and jsArmTimer does no harm. */
    if ([nav hasPrefix:@"http://"] || [nav hasPrefix:@"https://"]) {
        viewSource = 0;
        [self navigateTo:nav pushHistory:!replace];
        [self jsArmTimer];
        return YES;
    }
    if (delta) {
        if (delta < 0) [self backAction:nil];
        else [self forwardAction:nil];
        [self jsArmTimer];
        return YES;
    }
    if (s->dirty) {
        s->dirty = 0;
        if (!renderPending) {
            /* at most one redraw a second: a G5 lays out a big page in about that */
            double wait = lastJsRender + 1.0 - now_s();
            renderPending = YES;
            [self performSelector:@selector(jsRenderNow) withObject:nil
                       afterDelay:wait > 0 ? wait : 0];
        }
    }
    [self jsArmTimer];
    return NO;
}

- (void)jsArmTimer {
    double d;
    [jsTimer invalidate];
    [jsTimer release];
    jsTimer = nil;
    if (!js || !js->onMain || !js->page) return;
    d = pf_jsdom_next_delay(js->page);
    if (d < 0) return;
    if (d < 15) d = 15;   /* setTimeout(f, 0) loops must not take the whole Mac */
    jsTimer = [[NSTimer scheduledTimerWithTimeInterval:d / 1000.0 target:self
                                              selector:@selector(jsTimerFired:)
                                              userInfo:nil repeats:NO] retain];
}

- (void)jsTimerFired:(NSTimer *)t {
    PfScript *s = js;
    if (t == jsTimer) {
        [jsTimer autorelease];
        jsTimer = nil;
    }
    if (!s || !s->onMain || s->inCall) return;
    s->inCall++;
    pf_jsdom_pump(s->page);
    s->inCall--;
    if (s->dead) { [self jsFree:s]; return; }
    [self jsAfterCall];
}

/* Draw the scripted document. Every <a href> is drawn as a
 * pocketfox-js:N link (its real href kept in s->hrefs), so a click reaches
 * the element and its handlers; the real hrefs go back at once, so scripts
 * never see this. */
- (void)jsRenderNow {
    PfScript *s = js;
    PfNode *n, *root;
    size_t cap = 0, len = 0, k;
    char *html = NULL;
    NSPoint keep;
    renderPending = NO;
    if (!s || !s->onMain || s->inCall || !(root = pf_dom_root(s->doc))) return;

    for (k = 0; k < s->nlinks; k++) free(s->hrefs[k]);
    s->nlinks = 0;
    for (n = root; n; ) {
        PfNode *next;
        size_t hl;
        const char *href;
        if (pf_node_type(n) == PF_NODE_ELEMENT && (pf_node_is(n, "a") || pf_node_is(n, "area")) &&
            (href = pf_attr_get(n, "href", &hl)) != NULL) {
            char id[40];
            char *copy = (char *)malloc(hl + 1);
            if (s->nlinks == cap) {
                size_t nc = cap ? cap * 2 : 64;
                PfNode **nl = (PfNode **)realloc(s->links, nc * sizeof(PfNode *));
                char **nh = nl ? (char **)realloc(s->hrefs, nc * sizeof(char *)) : NULL;
                if (nl) s->links = nl;
                if (nh) { s->hrefs = nh; cap = nc; }
            }
            if (!copy || s->nlinks == cap) { free(copy); break; }
            memcpy(copy, href, hl);
            copy[hl] = '\0';
            snprintf(id, sizeof(id), "%s%lu", PF_HREF_JS, (unsigned long)s->nlinks);
            if (pf_attr_set(n, "href", id, strlen(id)) != PF_DOM_OK) { free(copy); break; }
            s->links[s->nlinks] = n;
            s->hrefs[s->nlinks++] = copy;
        }
        if ((next = pf_node_first_child(n)) != NULL) { n = next; continue; }
        while (n && n != root && !pf_node_next_sibling(n)) n = pf_node_parent(n);
        n = (n && n != root) ? pf_node_next_sibling(n) : NULL;
    }
    /* forms and controls carry keys too: a form the user sends from this
       drawing is then sent through its element (onsubmit, its own values) */
    free(s->fnodes);
    s->fnodes = NULL;
    s->nfnodes = 0;
    html = js_keyed_html(root, &s->fnodes, &s->nfnodes, &len);
    if (!html) html = pf_node_outer_html(root, &len);
    for (k = 0; k < s->nlinks; k++)
        pf_attr_set(s->links[k], "href", s->hrefs[k], strlen(s->hrefs[k]));
    if (!html) return;

    keep = [[scrollView contentView] bounds].origin;
    jsRender = YES;
    [self showRenderedHTML:html length:len baseURL:pageURL];
    jsRender = NO;
    s->keyedSeq = renderSeq;
    pf_extract_title(html, len, pageTitle, sizeof(pageTitle));
    if (pageTitle[0])
        [window setTitle:[NSString stringWithFormat:@"%@ - PocketFox", js_str(pageTitle)]];
    pf_free(html);
    [[scrollView contentView] scrollToPoint:keep];
    [scrollView reflectScrolledClipView:[scrollView contentView]];
    /* the links just recorded are all in the document: safe to reclaim */
    pf_jsdom_reclaim(s->page);
    lastJsRender = now_s();
}

/* The user clicked link N of the scripted page. */
- (void)jsClickLink:(unsigned long)n {
    PfScript *s = js;
    char *href, abs[2048];
    int go;
    if (!s || !s->onMain || s->inCall || n >= s->nlinks) return;
    href = strdup(s->hrefs[n]);
    if (!href) return;
    s->inCall++;
    go = pf_jsdom_click(s->page, s->links[n]);
    s->inCall--;
    if (s->dead) { [self jsFree:s]; free(href); return; }
    if (![self jsAfterCall] && go && pf_resolve_url(pageURL, href, abs, sizeof(abs)) == PF_URL_OK)
        [self followURL:js_str(abs)];
    free(href);
}

- (void)jsDialog:(NSMutableDictionary *)d {
    NSString *kind = [d objectForKey:@"kind"], *msg = [d objectForKey:@"msg"];
    if ([kind isEqualToString:@"alert"]) {
        NSRunAlertPanel(@"The page says:", @"%@", @"OK", nil, nil, msg);
    } else if ([kind isEqualToString:@"confirm"]) {
        int r = NSRunAlertPanel(@"The page asks:", @"%@", @"OK", @"Cancel", nil, msg);
        [d setObject:[NSNumber numberWithBool:r == NSAlertDefaultReturn] forKey:@"result"];
    } else {
        NSString *r = [self promptWithTitle:msg];
        if (r) [d setObject:r forKey:@"result"];
    }
}

/* -- XMLHttpRequest / fetch(): one thread per request, results back here */

- (void)jsStartNet:(NSValue *)v {
    PfNetJob *j = (PfNetJob *)[v pointerValue];
    if (!js || j->serial != js->serial) {   /* page gone before it started */
        free(j->body);
        free(j);
        return;
    }
    if (!netJobs) netJobs = [[NSMutableArray alloc] init];
    [netJobs addObject:v];
    [NSThread detachNewThreadSelector:@selector(jsNetThread:) toTarget:self withObject:v];
}

- (void)jsNetThread:(NSValue *)v {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    PfNetJob *j = (PfNetJob *)[v pointerValue];
    if (!j->cancel) {
        if (j->post)
            j->resp = http_post(j->url, 5, &j->cancel, 0, j->ctype, j->body ? j->body : "",
                                j->body_len);
        else
            j->resp = http_fetch_opts(j->url, 5, &j->cancel, 0);
    }
    [self performSelectorOnMainThread:@selector(jsNetDone:) withObject:v waitUntilDone:NO];
    [pool release];
}

- (void)jsNetDone:(NSValue *)v {
    PfNetJob *j = (PfNetJob *)[v pointerValue];
    PfScript *s = js;
    [netJobs removeObject:v];
    if (j->cancel || !s || j->serial != s->serial) {
        http_response_free(j->resp);
        free(j->body);
        free(j);
        return;
    }
    if (!s->onMain || modalForm) {   /* first scripts still running, or a form
                                        panel is up (the page must stay put): keep it */
        if (!s->early) s->early = [[NSMutableArray alloc] init];
        [s->early addObject:v];
        return;
    }
    [self jsDeliver:j];   /* allowed even inside a call (e.g. under an alert) */
    if (s->inCall) return;   /* that call's jsAfterCall arms the timer */
    s->inCall++;
    pf_jsdom_pump(s->page);
    s->inCall--;
    if (s->dead) { [self jsFree:s]; return; }
    [self jsAfterCall];
}

/* Hand one finished request to the page (main thread, page on main) and
 * free the job. */
- (void)jsDeliver:(PfNetJob *)j {
    HttpResponse *r = j->resp;
    const char *err = NULL, *hdr = NULL;
    char fo[300];
    if (!r) err = "out of memory";
    else if (r->status_code < 0) err = r->error[0] ? r->error : "network error";
    else if (r->truncated) err = "response too large";
    else if (j->same_origin &&
             (js_origin(r->final_url, fo, sizeof(fo)) != 0 || strcasecmp(fo, j->origin) != 0))
        err = "redirected to another site";   /* no CORS here: refuse to read it */
    if (!err && r->headers) {
        hdr = strstr(r->headers, "\r\n");    /* skip the status line */
        hdr = hdr ? hdr + 2 : r->headers;
    }
    pf_jsdom_net_done(js->page, j->id, r ? r->status_code : 0, hdr,
                      err ? NULL : r->body, err ? 0 : r->body_len, err);
    http_response_free(r);
    free(j->body);
    free(j);
}

- (void)jsCancelNet:(NSArray *)a {
    int serial = [[a objectAtIndex:0] intValue], jid = [[a objectAtIndex:1] intValue];
    unsigned i;
    for (i = 0; i < [netJobs count]; i++) {
        PfNetJob *j = (PfNetJob *)[[netJobs objectAtIndex:i] pointerValue];
        if (j->serial == serial && j->id == jid) j->cancel = 1;
    }
}

/* Stop the shown page's scripts: timer, requests, redraws. A page still
 * running its first scripts on the loader thread is freed when they end
 * (jsScriptsDone sees it is no longer js). */
- (void)jsTeardown {
    PfScript *s = js;
    unsigned i;
    [jsTimer invalidate];
    [jsTimer release];
    jsTimer = nil;
    if (renderPending) {
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(jsRenderNow)
                                                   object:nil];
        renderPending = NO;
    }
    for (i = 0; i < [netJobs count]; i++)
        ((PfNetJob *)[[netJobs objectAtIndex:i] pointerValue])->cancel = 1;
    js = NULL;
    if (!s) return;
    s->cancel = 1;
    if (s->onMain) {
        if (s->inCall) s->dead = 1;   /* freed when that call returns */
        else [self jsFree:s];
    }
}

- (void)jsFree:(PfScript *)s {
    size_t k;
    unsigned i;
    if (s->page) pf_jsdom_free(s->page);   /* its net_cancel calls only queue */
    if (s->doc) pf_dom_free(s->doc);
    for (k = 0; k < s->nlinks; k++) free(s->hrefs[k]);
    free(s->hrefs);
    free(s->links);
    free(s->fnodes);
    for (i = 0; i < [s->early count]; i++) {
        PfNetJob *j = (PfNetJob *)[[s->early objectAtIndex:i] pointerValue];
        http_response_free(j->resp);
        free(j->body);
        free(j);
    }
    [s->early release];
    free(s->html);
    free(s->navURL);
    free(s->prompt);
    free(s);
}

@end

/* ============================================
 * Application delegate: app-wide settings and windows
 * ============================================ */

@interface PfAppDelegate : NSObject
- (void)newWindowAction:(id)sender;
- (void)readerModeAction:(id)sender;
- (void)layoutAction:(id)sender;
- (void)javaScriptAction:(id)sender;
- (void)pageStyleAction:(id)sender;
- (void)liteModeAction:(id)sender;
- (void)zoomAction:(id)sender;
- (void)clearCookiesAction:(id)sender;
- (void)skinAction:(id)sender;
- (void)historyItemAction:(id)sender;
- (void)clearHistoryAction:(id)sender;
- (void)showDownloadsAction:(id)sender;
@end

@implementation PfAppDelegate

- (void)newWindowAction:(id)sender {
    [[PfBrowser openWindowWithURL:nil] openLocationAction:sender];
}

- (void)readerModeAction:(id)sender {
    g_readerMode = !g_readerMode;
    if ([sender respondsToSelector:@selector(setState:)])
        [sender setState:g_readerMode ? NSOnState : NSOffState];
    [PfBrowser rerenderAll];
}

- (void)skinAction:(id)sender {
    g_skin = RETRO ? 0 : 1;
    if ([sender respondsToSelector:@selector(setState:)])
        [sender setState:RETRO ? NSOnState : NSOffState];
    [[NSUserDefaults standardUserDefaults] setInteger:g_skin forKey:@"Skin"];
    [PfBrowser reskinAll];
}

- (void)layoutAction:(id)sender {
    g_layout = !g_layout;
    if ([sender respondsToSelector:@selector(setState:)])
        [sender setState:g_layout ? NSOnState : NSOffState];
    [[NSUserDefaults standardUserDefaults] setBool:g_layout forKey:@"ClassicLayout"];
    [PfBrowser rerenderAll];
}

- (void)javaScriptAction:(id)sender {
    g_runJS = !g_runJS;
    if ([sender respondsToSelector:@selector(setState:)])
        [sender setState:g_runJS ? NSOnState : NSOffState];
    [[NSUserDefaults standardUserDefaults] setBool:g_runJS forKey:@"RunJavaScript"];
    [PfBrowser rerenderAll];
}

/* View > Page Style: Automatic (tag 0), Classic (1), Modern (2). */
- (void)pageStyleAction:(id)sender {
    NSMenu *m = [sender menu];
    int i;
    g_pageStyle = (int)[sender tag];
    for (i = 0; i < [m numberOfItems]; i++) {
        NSMenuItem *it = [m itemAtIndex:i];
        [it setState:[it tag] == g_pageStyle ? NSOnState : NSOffState];
    }
    [[NSUserDefaults standardUserDefaults] setInteger:g_pageStyle forKey:@"PageStyle"];
    [PfBrowser rerenderAll];
}

- (void)liteModeAction:(id)sender {
    g_preferLite = !g_preferLite;
    if ([sender respondsToSelector:@selector(setState:)])
        [sender setState:g_preferLite ? NSOnState : NSOffState];
}

- (void)zoomAction:(id)sender {
    static const float steps[] = { 0.85f, 1.0f, 1.15f, 1.3f, 1.5f, 1.75f, 2.0f };
    int n = (int)(sizeof(steps) / sizeof(steps[0])), i, cur = 1;
    int dir = (int)[sender tag];             /* +1 bigger, -1 smaller, 0 actual size */
    for (i = 0; i < n; i++) if (g_zoom > steps[i] - 0.01f) cur = i;
    cur = dir == 0 ? 1 : cur + dir;
    if (cur < 0) cur = 0;
    if (cur >= n) cur = n - 1;
    if (steps[cur] == g_zoom) return;
    g_zoom = steps[cur];
    [[NSUserDefaults standardUserDefaults] setFloat:g_zoom forKey:@"TextZoom"];
    [PfBrowser rerenderAll];
}

- (void)clearCookiesAction:(id)sender {
    pf_cookies_clear();
    unlink([cookie_file() fileSystemRepresentation]);
    [[g_browsers lastObject] setStatus:@"Cookies cleared"];
}

- (void)showDownloadsAction:(id)sender {
    [[PfDownloads shared] showWindow:sender];
}

- (void)applicationWillTerminate:(NSNotification *)n {
    [PfBrowser saveSession];
    [PfDownloads quitting];   /* running downloads pause; their .part files stay */
    http_close_idle();   /* also saves the TLS session cleanly */
    pf_cookies_save([cookie_file() fileSystemRepresentation], time(NULL));
    pf_history_save([history_file() fileSystemRepresentation]);
}

/* The History menu is rebuilt each time it opens (NSMenu delegate):
 * the 25 most recent pages, newest first, then Clear History. */
- (void)menuNeedsUpdate:(NSMenu *)menu {
    size_t i, n = pf_history_count();
    while ([menu numberOfItems] > 0) [menu removeItemAtIndex:0];
    if (n == 0) {
        [[menu addItemWithTitle:@"(no history)" action:nil keyEquivalent:@""] setEnabled:NO];
    }
    for (i = 0; i < n && i < 25; i++) {
        const char *url, *title;
        NSString *t, *u;
        NSMenuItem *it;
        if (pf_history_get(i, &url, &title, NULL) != 0) break;
        u = [NSString stringWithUTF8String:url];
        t = title[0] ? [NSString stringWithUTF8String:title] : nil;
        if (!u) continue;
        if (!t) t = u;
        if ([t length] > 60) {   /* cut on a whole character */
            NSRange r = [t rangeOfComposedCharacterSequenceAtIndex:57];
            t = [[t substringToIndex:r.location] stringByAppendingString:@"..."];
        }
        it = [menu addItemWithTitle:t action:@selector(historyItemAction:) keyEquivalent:@""];
        [it setTarget:self];
        [it setRepresentedObject:u];
        [it setToolTip:u];
    }
    [menu addItem:[NSMenuItem separatorItem]];
    [[menu addItemWithTitle:@"Clear History" action:@selector(clearHistoryAction:)
              keyEquivalent:@""] setTarget:self];
}

/* Open a History item in the front window, or a new one if none is open. */
- (void)historyItemAction:(id)sender {
    NSString *url = [sender representedObject];
    id front = [[NSApp mainWindow] delegate];
    if (!url) return;
    if ([front isKindOfClass:[PfBrowser class]])
        [front navigateTo:url pushHistory:YES];
    else
        [PfBrowser openWindowWithURL:url];
}

- (void)clearHistoryAction:(id)sender {
    pf_history_clear();
    unlink([history_file() fileSystemRepresentation]);
    [[g_browsers lastObject] setStatus:@"History cleared"];
}

/* Like other Mac browsers, closing the last window leaves the app
 * running; clicking its Dock icon opens a new window. */
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    return NO;
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    if (![g_browsers count]) [PfBrowser openWindowWithURL:nil];
    return NO;
}

@end

/* ============================================
 * Main
 * ============================================ */

int main(int argc, char *argv[]) {
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];

    pocketfox_ssl_init();
    pf_cookies_load([cookie_file() fileSystemRepresentation], time(NULL));
    {
        float z = [[NSUserDefaults standardUserDefaults] floatForKey:@"TextZoom"];
        if (z >= 0.8f && z <= 2.05f) g_zoom = z;
    }
    {   /* Classic skin unless the user turned it off */
        NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
        if ([d objectForKey:@"Skin"]) g_skin = [d integerForKey:@"Skin"] == 0 ? 0 : 1;
        if ([d objectForKey:@"ClassicLayout"]) g_layout = [d boolForKey:@"ClassicLayout"] ? 1 : 0;
        if ([d objectForKey:@"RunJavaScript"]) g_runJS = [d boolForKey:@"RunJavaScript"] ? 1 : 0;
        if ([d objectForKey:@"PageStyle"]) {
            int ps = (int)[d integerForKey:@"PageStyle"];
            g_pageStyle = ps >= 0 && ps <= 2 ? ps : 0;
        }
    }

    [NSApplication sharedApplication];

    PfAppDelegate *app = [[PfAppDelegate alloc] init];
    [NSApp setDelegate:app];
    bookmarks_load(&g_bookmarks);
    pf_history_load([history_file() fileSystemRepresentation], time(NULL));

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
    /* Without a nib, Cocoa also needs to be told which menu is the
     * application menu, or the menu bar shows "PocketFox" twice.
     * setAppleMenu: exists on 10.4 and 10.5 but is not in their headers. */
    if ([NSApp respondsToSelector:@selector(setAppleMenu:)])
        [NSApp performSelector:@selector(setAppleMenu:) withObject:appMenu];

    /* File menu. Window commands (here and in Navigate) have no target:
     * Cocoa sends them along the responder chain to the front window's
     * PfBrowser (its window delegate), so they act on that window. */
    NSMenuItem *fileMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:fileMenuItem];
    NSMenu *fileMenu = [[NSMenu alloc] initWithTitle:@"File"];
    [[fileMenu addItemWithTitle:@"New Window" action:@selector(newWindowAction:)
                  keyEquivalent:@"n"] setTarget:app];
    [fileMenu addItemWithTitle:@"Open Location..." action:@selector(openLocationAction:)
                 keyEquivalent:@"l"];
    [fileMenu addItem:[NSMenuItem separatorItem]];
    [fileMenu addItemWithTitle:@"Close Window" action:@selector(performClose:)
                 keyEquivalent:@"w"];
    [fileMenuItem setSubmenu:fileMenu];

    /* Edit menu. Without it, text fields get no Cut/Copy/Paste/Select All
     * keys at all: in Cocoa those are menu key equivalents, sent to
     * whatever has focus (nil target = the first responder). */
    NSMenuItem *editMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:editMenuItem];
    NSMenu *editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [editMenu addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [editMenu addItem:[NSMenuItem separatorItem]];
    [editMenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [editMenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [editMenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [editMenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    [editMenu addItem:[NSMenuItem separatorItem]];
    /* NSTextView's own find panel: nil target, so the actions go to the
     * page text view (or the URL bar's field editor when it has focus). */
    {
        NSString *titles[4] = { @"Find...", @"Find Next", @"Find Previous", @"Use Selection for Find" };
        NSString *keys[4] = { @"f", @"g", @"G", @"e" };
        int tags[4] = { NSFindPanelActionShowFindPanel, NSFindPanelActionNext,
                        NSFindPanelActionPrevious, NSFindPanelActionSetFindString };
        int k;
        for (k = 0; k < 4; k++)
            [[editMenu addItemWithTitle:titles[k] action:@selector(performFindPanelAction:)
                          keyEquivalent:keys[k]] setTag:tags[k]];
    }
    [editMenuItem setSubmenu:editMenu];

    /* View menu */
    NSMenuItem *viewMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:viewMenuItem];
    NSMenu *viewMenu = [[NSMenu alloc] initWithTitle:@"View"];
    NSMenuItem *srcItem = [[NSMenuItem alloc]
        initWithTitle:@"View Source"
               action:@selector(viewSourceAction:)
        keyEquivalent:@"u"];
    [viewMenu addItem:srcItem];
    NSMenuItem *readerItem = [[NSMenuItem alloc]
        initWithTitle:@"Reader Mode"
               action:@selector(readerModeAction:)
        keyEquivalent:@"r"];
    [readerItem setTarget:app];
    [readerItem setState:NSOnState];
    [viewMenu addItem:readerItem];
    {
        NSMenuItem *layoutItem = [[NSMenuItem alloc]
            initWithTitle:@"Classic Page Layout (tables, pictures, colors)"
                   action:@selector(layoutAction:) keyEquivalent:@""];
        [layoutItem setTarget:app];
        [layoutItem setState:g_layout ? NSOnState : NSOffState];
        [viewMenu addItem:layoutItem];
        [layoutItem release];
    }
    {
        NSMenuItem *jsItem = [[NSMenuItem alloc] initWithTitle:@"Run JavaScript"
                                                        action:@selector(javaScriptAction:)
                                                 keyEquivalent:@""];
        [jsItem setTarget:app];
        [jsItem setState:g_runJS ? NSOnState : NSOffState];
        [viewMenu addItem:jsItem];
        [jsItem release];
    }
    {
        NSString *names[3] = { @"Automatic (detect each page)", @"Always Classic", @"Always Modern" };
        NSMenuItem *styleItem = [[NSMenuItem alloc] initWithTitle:@"Page Style" action:NULL
                                                    keyEquivalent:@""];
        NSMenu *styleMenu = [[NSMenu alloc] initWithTitle:@"Page Style"];
        int i;
        for (i = 0; i < 3; i++) {
            NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:names[i]
                                                        action:@selector(pageStyleAction:)
                                                 keyEquivalent:@""];
            [it setTag:i];
            [it setTarget:app];
            [it setState:i == g_pageStyle ? NSOnState : NSOffState];
            [styleMenu addItem:it];
            [it release];
        }
        [styleItem setSubmenu:styleMenu];
        [viewMenu addItem:styleItem];
        [styleMenu release];
        [styleItem release];
    }
    NSMenuItem *liteItem = [[NSMenuItem alloc]
        initWithTitle:@"Prefer Text-Only News Sites"
               action:@selector(liteModeAction:)
        keyEquivalent:@""];
    [liteItem setTarget:app];
    [liteItem setState:NSOnState];
    [viewMenu addItem:liteItem];
    [viewMenu addItem:[NSMenuItem separatorItem]];
    {
        NSString *titles[3] = { @"Bigger Text", @"Smaller Text", @"Actual Size" };
        NSString *keys[3] = { @"=", @"-", @"0" };
        int tags[3] = { 1, -1, 0 }, k;
        for (k = 0; k < 3; k++) {
            NSMenuItem *it = [viewMenu addItemWithTitle:titles[k] action:@selector(zoomAction:)
                                          keyEquivalent:keys[k]];
            [it setTag:tags[k]];
            [it setTarget:app];
        }
    }
    [viewMenu addItem:[NSMenuItem separatorItem]];
    {
        NSMenuItem *skinItem = [viewMenu addItemWithTitle:@"Classic Skin"
                                                   action:@selector(skinAction:)
                                            keyEquivalent:@""];
        [skinItem setTarget:app];
        [skinItem setState:RETRO ? NSOnState : NSOffState];
    }
    [viewMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem *cookieItem = [[NSMenuItem alloc]
        initWithTitle:@"Clear Cookies"
               action:@selector(clearCookiesAction:)
        keyEquivalent:@""];
    [cookieItem setTarget:app];
    [viewMenu addItem:cookieItem];
    [viewMenuItem setSubmenu:viewMenu];

    /* Navigate menu */
    NSMenuItem *navMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:navMenuItem];
    NSMenu *navMenu = [[NSMenu alloc] initWithTitle:@"Navigate"];

    NSMenuItem *backItem = [[NSMenuItem alloc]
        initWithTitle:@"Back" action:@selector(backAction:) keyEquivalent:@"["];
    [navMenu addItem:backItem];

    NSMenuItem *fwdItem = [[NSMenuItem alloc]
        initWithTitle:@"Forward" action:@selector(forwardAction:) keyEquivalent:@"]"];
    [navMenu addItem:fwdItem];

    NSMenuItem *stopItem = [[NSMenuItem alloc]
        initWithTitle:@"Stop" action:@selector(stopAction:) keyEquivalent:@"."];
    [navMenu addItem:stopItem];
    [navMenu addItem:[NSMenuItem separatorItem]];
    NSMenuItem *bmItem = [[NSMenuItem alloc]
        initWithTitle:@"Bookmark This Page" action:@selector(addBookmarkAction:) keyEquivalent:@"d"];
    [navMenu addItem:bmItem];
    NSMenuItem *unbmItem = [[NSMenuItem alloc]
        initWithTitle:@"Remove Bookmark for This Page" action:@selector(removeBookmarkAction:)
        keyEquivalent:@""];
    [navMenu addItem:unbmItem];

    [navMenuItem setSubmenu:navMenu];

    /* History menu: filled in when it opens (PfAppDelegate menuNeedsUpdate:) */
    NSMenuItem *histMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:histMenuItem];
    NSMenu *histMenu = [[NSMenu alloc] initWithTitle:@"History"];
    [histMenu setDelegate:app];
    [histMenuItem setSubmenu:histMenu];

    /* Window menu: Downloads (Cmd-Option-L, as in Safari) */
    {
        NSMenuItem *winMenuItem = [[NSMenuItem alloc] init];
        NSMenu *winMenu = [[NSMenu alloc] initWithTitle:@"Window"];
        NSMenuItem *dl = [[NSMenuItem alloc] initWithTitle:@"Downloads"
                                                    action:@selector(showDownloadsAction:)
                                             keyEquivalent:@"l"];
        [dl setKeyEquivalentModifierMask:NSCommandKeyMask | NSAlternateKeyMask];
        [dl setTarget:app];
        [winMenu addItem:dl];
        [dl release];
        [winMenuItem setSubmenu:winMenu];
        [mainMenu addItem:winMenuItem];
        [NSApp setWindowsMenu:winMenu];   /* Cocoa lists the open windows below */
        [winMenu release];
        [winMenuItem release];
    }

    [NSApp setMainMenu:mainMenu];

    /* First window, with an optional start page:
     * PocketFox.app/Contents/MacOS/PocketFox URL. Arguments starting
     * with "-" are skipped (Finder passes -psn_0_NNN). */
    {
        NSString *start = nil;
        int i;
        for (i = 1; i < argc; i++) {
            if (argv[i][0] != '-') {
                start = [NSString stringWithUTF8String:argv[i]];
                break;
            }
        }
        /* A URL given on the command line wins; else reopen last
         * session's windows; else one new window. */
        if (start || ![PfBrowser restoreSession])
            [PfBrowser openWindowWithURL:start];
        [PfDownloads launched];   /* downloads cut off by the last Quit carry on */
    }

    /* Run */
    [NSApp run];

    pocketfox_ssl_shutdown();
    [pool release];

    return 0;
}
