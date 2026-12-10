/* SPDX-License-Identifier: MIT
 * pocketfox_skin — Classic skin artwork. See pocketfox_skin.h.
 */
#import "pocketfox_skin.h"
#include <math.h>
#include "pocketfox_logo.h"

static NSColor *rgb(float r, float g, float b) {
    return [NSColor colorWithCalibratedRed:r green:g blue:b alpha:1.0f];
}

NSColor *pf_skin_page_color(void)    { return rgb(0.753f, 0.753f, 0.753f); }   /* #C0C0C0 */
NSColor *pf_skin_link_color(void)    { return rgb(0.0f, 0.0f, 0.8f); }          /* #0000CC */
NSColor *pf_skin_visited_color(void) { return rgb(0.333f, 0.102f, 0.545f); }    /* #551A8B */

/* Fill a shape, then outline it dark: the flat, chunky 90s icon look. */
static void fill_outline(NSBezierPath *p, NSColor *fill) {
    [fill set];
    [p fill];
    [[NSColor colorWithCalibratedWhite:0.12f alpha:1.0f] set];
    [p setLineWidth:1.0f];
    [p setLineJoinStyle:NSRoundLineJoinStyle];
    [p stroke];
}

static NSBezierPath *poly(const float *xy, int n) {
    NSBezierPath *p = [NSBezierPath bezierPath];
    int i;
    [p moveToPoint:NSMakePoint(xy[0], xy[1])];
    for (i = 1; i < n; i++) [p lineToPoint:NSMakePoint(xy[2 * i], xy[2 * i + 1])];
    [p closePath];
    return p;
}

static void draw_icon(int which) {
    /* 24x24, origin bottom-left. Points are on .5 so 1 px lines are crisp. */
    switch (which) {
    case PF_ICON_BACK: {
        static const float a[] = { 2.5f, 12, 11.5f, 21, 11.5f, 15.5f, 21.5f, 15.5f,
                                   21.5f, 8.5f, 11.5f, 8.5f, 11.5f, 3 };
        fill_outline(poly(a, 7), rgb(0.16f, 0.58f, 0.30f));
        break;
    }
    case PF_ICON_FORWARD: {
        static const float a[] = { 21.5f, 12, 12.5f, 21, 12.5f, 15.5f, 2.5f, 15.5f,
                                   2.5f, 8.5f, 12.5f, 8.5f, 12.5f, 3 };
        fill_outline(poly(a, 7), rgb(0.16f, 0.58f, 0.30f));
        break;
    }
    case PF_ICON_RELOAD: {
        /* An arc from the top round to the right side, arrowhead pointing on. */
        NSBezierPath *arc = [NSBezierPath bezierPath];
        static const float head[] = { 15, 12.5f, 22.5f, 12.5f, 18.75f, 17.5f };
        [arc appendBezierPathWithArcWithCenter:NSMakePoint(12, 11.5f) radius:6.75f
                                    startAngle:80 endAngle:360 clockwise:NO];
        [[NSColor colorWithCalibratedWhite:0.12f alpha:1.0f] set];
        [arc setLineWidth:5.0f];
        [arc stroke];
        [rgb(0.25f, 0.45f, 0.85f) set];
        [arc setLineWidth:3.0f];
        [arc stroke];
        fill_outline(poly(head, 3), rgb(0.25f, 0.45f, 0.85f));
        break;
    }
    case PF_ICON_STOP: {
        float a[16];
        int i;
        for (i = 0; i < 8; i++) {   /* an octagon, flat side up */
            double t = (22.5 + 45.0 * i) * M_PI / 180.0;
            a[2 * i] = 12.0f + 9.5f * (float)cos(t);
            a[2 * i + 1] = 12.0f + 9.5f * (float)sin(t);
        }
        fill_outline(poly(a, 8), rgb(0.85f, 0.12f, 0.10f));
        [[NSColor whiteColor] set];
        NSRectFill(NSMakeRect(7, 10.5f, 10, 3));
        break;
    }
    case PF_ICON_HOME: {
        static const float roof[] = { 2, 12, 12, 21.5f, 22, 12 };
        NSBezierPath *body = [NSBezierPath bezierPathWithRect:NSMakeRect(5.5f, 2.5f, 13, 10)];
        fill_outline(body, rgb(0.93f, 0.85f, 0.62f));
        fill_outline(poly(roof, 3), rgb(0.78f, 0.20f, 0.14f));
        fill_outline([NSBezierPath bezierPathWithRect:NSMakeRect(10.5f, 2.5f, 4, 6.5f)],
                     rgb(0.45f, 0.28f, 0.12f));
        break;
    }
    }
}

NSImage *pf_skin_icon(int which) {
    static NSImage *cache[PF_ICON_COUNT];
    if (which < 0 || which >= PF_ICON_COUNT) return nil;
    if (!cache[which]) {
        NSImage *img = [[NSImage alloc] initWithSize:NSMakeSize(24, 24)];
        [img lockFocus];
        [[NSGraphicsContext currentContext] setShouldAntialias:YES];
        draw_icon(which);
        [img unlockFocus];
        cache[which] = img;   /* kept for the life of the app */
    }
    return cache[which];
}

static NSImage *embedded_image(const unsigned char *bytes, size_t len, float pts) {
    NSData *d = [NSData dataWithBytes:bytes length:len];
    NSImage *img = [[NSImage alloc] initWithData:d];   /* kept for the life of the app */
    [img setSize:NSMakeSize(pts, pts)];
    return img;
}

NSImage *pf_skin_logo_mark(void) {
    static NSImage *img;
    if (!img) img = embedded_image(pf_logo_mark, sizeof(pf_logo_mark), 48);
    return img;
}

NSImage *pf_skin_logo_full(void) {
    static NSImage *img;
    if (!img) img = embedded_image(pf_logo_full, sizeof(pf_logo_full), 160);
    return img;
}

@implementation PfThrobber

- (BOOL)isSpinning {
    return timer != nil;
}

- (void)tick:(NSTimer *)t {
    phase = (phase + 1) % 12;
    [self setNeedsDisplay:YES];
}

- (void)setSpinning:(BOOL)on {
    if (on && !timer) {
        timer = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self
                                               selector:@selector(tick:)
                                               userInfo:nil repeats:YES];
        /* keep turning while the user scrolls or drags */
        [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSEventTrackingRunLoopMode];
    } else if (!on && timer) {
        [timer invalidate];   /* the run loop releases it, and its hold on us */
        timer = nil;
        phase = 0;
    }
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)r {
    NSRect b = [self bounds];
    NSPoint c = NSMakePoint(NSMidX(b), NSMidY(b));
    float R = (float)(MIN(b.size.width, b.size.height) / 2.0 - 10.0);
    NSBezierPath *p;
    int k;

    /* Sunken panel: dark sky, shadow top-left, light bottom-right. */
    [rgb(0.08f, 0.10f, 0.28f) set];
    NSRectFill(b);
    [[NSColor colorWithCalibratedWhite:0.35f alpha:1.0f] set];
    NSRectFill(NSMakeRect(b.origin.x, NSMaxY(b) - 1, b.size.width, 1));
    NSRectFill(NSMakeRect(b.origin.x, b.origin.y, 1, b.size.height));
    [[NSColor colorWithCalibratedWhite:0.92f alpha:1.0f] set];
    NSRectFill(NSMakeRect(b.origin.x, b.origin.y, b.size.width, 1));
    NSRectFill(NSMakeRect(NSMaxX(b) - 1, b.origin.y, 1, b.size.height));

    /* The globe: ocean, a meridian, the equator. */
    p = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - R, c.y - R, 2 * R, 2 * R)];
    [rgb(0.20f, 0.45f, 0.85f) set];
    [p fill];
    [rgb(0.70f, 0.85f, 1.0f) set];
    [p setLineWidth:1.0f];
    [p stroke];
    p = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(c.x - R * 0.45f, c.y - R, R * 0.9f, 2 * R)];
    [p setLineWidth:1.0f];
    [p stroke];
    p = [NSBezierPath bezierPath];
    [p moveToPoint:NSMakePoint(c.x - R, c.y)];
    [p lineToPoint:NSMakePoint(c.x + R, c.y)];
    [p setLineWidth:1.0f];
    [p stroke];

    /* The comet: a head and a fading tail on an orbit around the globe.
     * Still (and small) when idle, circling when a page is loading. */
    for (k = (timer ? 4 : 0); k >= 0; k--) {
        double ang = (60.0 - 30.0 * phase + 18.0 * k) * M_PI / 180.0;
        float orbit = R + 5.0f, s = 5.0f - (float)k * 0.8f;
        float x = c.x + orbit * (float)cos(ang), y = c.y + orbit * (float)sin(ang);
        [[NSColor colorWithCalibratedRed:1.0f green:0.75f - 0.08f * k blue:0.2f
                                   alpha:1.0f - 0.18f * k] set];
        [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(x - s / 2, y - s / 2, s, s)] fill];
    }
}

@end
