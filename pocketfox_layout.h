/* SPDX-License-Identifier: MIT
 * pocketfox_layout — classic page layout on top of the rendered text:
 * tables (NSTextTable), inline images (NSTextAttachment), <body> and
 * <font> colors and sizes, <center>. Draws what pf_render_page_opts(...,
 * PF_OPT_LAYOUT) describes, the way a 1996 browser laid a page out.
 * Everything used here exists on Mac OS X 10.4.
 */
#ifndef POCKETFOX_LAYOUT_H
#define POCKETFOX_LAYOUT_H

#import <Cocoa/Cocoa.h>
#include "pocketfox_render.h"

/* 0xRRGGBB to a color, or nil for PF_NO_COLOR. */
NSColor *pf_layout_color(long rgb);

/* Apply the page's layout to as, which holds page->text (UTF-16 offsets
 * from pf_utf16_offsets() when utf8, else byte = character). Links must
 * already be applied: image placeholders inside links lose the underline,
 * and <body text>/<font color> color only text that is not a link.
 * baseSize is the body font size (HTML size 3); width the text container's.
 * Returns the images to load, one NSDictionary each:
 *   @"pos" NSNumber (character index of the attachment), @"src" NSString
 *   (as written), @"w"/@"h" NSNumber (attribute size, 0 = unknown). */
NSArray *pf_layout_apply(NSMutableAttributedString *as, const PfPage *page, BOOL utf8,
                         float baseSize, float width);

/* Put a loaded picture into the attachment at pos (the page must not have
 * changed since pf_layout_apply). */
void pf_layout_set_image(NSTextStorage *ts, unsigned long pos, NSImage *img);

#endif
