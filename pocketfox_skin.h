/* SPDX-License-Identifier: MIT
 * pocketfox_skin — artwork for the Classic skin: a 90s browser toolbar
 * inside an Aqua window. Everything is drawn in code with NSBezierPath
 * (no image files, no NSGradient), so it builds and runs on 10.4 Tiger.
 */
#ifndef POCKETFOX_SKIN_H
#define POCKETFOX_SKIN_H

#import <Cocoa/Cocoa.h>

enum {
    PF_ICON_BACK,
    PF_ICON_FORWARD,
    PF_ICON_RELOAD,
    PF_ICON_STOP,
    PF_ICON_HOME,
    PF_ICON_COUNT
};

/* A 24x24 toolbar icon, drawn once and kept. Cocoa dims it when its
 * button is disabled. */
NSImage *pf_skin_icon(int which);

/* The Elyan Labs logo, 121x44 points (drawn from a 2x bitmap so it stays
 * sharp with bigger text). Decoded once and kept. */
NSImage *pf_skin_logo(void);

NSColor *pf_skin_page_color(void);      /* the grey page of a 90s browser */
NSColor *pf_skin_link_color(void);      /* unvisited link: blue */
NSColor *pf_skin_visited_color(void);   /* visited link: purple */

/* The busy indicator in the toolbar's corner: a globe that a comet
 * circles while a page loads. Animates only while spinning (a 10 Hz
 * timer), so it costs nothing when idle. Call setSpinning:NO before
 * the view goes away: the timer holds a reference to it. */
@interface PfThrobber : NSView {
    NSTimer *timer;
    int      phase;
}
- (void)setSpinning:(BOOL)on;
- (BOOL)isSpinning;
@end

#endif
