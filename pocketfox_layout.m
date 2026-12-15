/* SPDX-License-Identifier: MIT
 * pocketfox_layout — classic page layout. See pocketfox_layout.h.
 *
 * Tables become NSTextTable: every paragraph inside a cell carries the
 * cell's NSTextTableBlock in its paragraph style's textBlocks, outermost
 * table first, which is how AppKit nests tables. Images are U+FFFC already
 * (the attachment character), so turning a placeholder into a picture
 * never moves any text.
 */
#import "pocketfox_layout.h"
#include <stdlib.h>
#include <string.h>

NSColor *pf_layout_color(long rgb) {
    if (rgb < 0) return nil;
    return [NSColor colorWithCalibratedRed:((rgb >> 16) & 255) / 255.0f
                                     green:((rgb >> 8) & 255) / 255.0f
                                      blue:(rgb & 255) / 255.0f
                                     alpha:1.0f];
}

/* HTML <font size=1..7> in points, for a body (size 3) of base points:
 * Netscape's steps, scaled. */
static float font_points(int size, float base) {
    static const float steps[8] = { 0, 10, 13, 16, 18, 24, 32, 48 };
    if (size < 1) size = 1;
    if (size > 7) size = 7;
    return steps[size] * base / 16.0f;
}

/* An empty picture of the given size: holds the place until the image arrives. */
static NSImage *blank_image(int w, int h) {
    NSImage *img;
    if (w <= 0) w = 24;
    if (h <= 0) h = 24;
    img = [[[NSImage alloc] initWithSize:NSMakeSize(w, h)] autorelease];
    [img lockFocus];
    [[NSColor clearColor] set];
    NSRectFill(NSMakeRect(0, 0, w, h));
    [img unlockFocus];
    return img;
}

static NSAttributedString *attachment_string(NSImage *img) {
    NSTextAttachment *att = [[[NSTextAttachment alloc] init] autorelease];
    NSTextAttachmentCell *cell = [[[NSTextAttachmentCell alloc] initImageCell:img] autorelease];
    [att setAttachmentCell:cell];
    return [NSAttributedString attributedStringWithAttachment:att];
}

void pf_layout_set_image(NSTextStorage *ts, unsigned long pos, NSImage *img) {
    NSTextAttachment *att;
    NSTextAttachmentCell *cell;
    if (pos >= [ts length] || [[ts string] characterAtIndex:pos] != 0xFFFC) return;
    att = [[[NSTextAttachment alloc] init] autorelease];
    cell = [[[NSTextAttachmentCell alloc] initImageCell:img] autorelease];
    [att setAttachmentCell:cell];
    [ts addAttribute:NSAttachmentAttributeName value:att range:NSMakeRange(pos, 1)];
}

/* Offsets of the page's layout records as string indexes, in one array:
 * cells (start, end pairs), then aligns (pairs), fonts (pairs), images. */
typedef struct {
    unsigned long *cs;
} U16;

static int convert_offsets(const PfPage *p, BOOL utf8, U16 *u) {
    size_t n = 2 * p->ncells + 2 * p->naligns + 2 * p->nfonts + p->nimages, k, j = 0;
    size_t *off;
    unsigned long *all;
    memset(u, 0, sizeof(*u));
    if (n == 0) return 0;
    off = (size_t *)malloc(n * sizeof(size_t));
    all = (unsigned long *)malloc(n * sizeof(unsigned long));
    if (!off || !all) { free(off); free(all); return -1; }
    for (k = 0; k < p->ncells; k++) { off[j++] = p->cells[k].start; off[j++] = p->cells[k].end; }
    for (k = 0; k < p->naligns; k++) { off[j++] = p->aligns[k].start; off[j++] = p->aligns[k].end; }
    for (k = 0; k < p->nfonts; k++) { off[j++] = p->fonts[k].start; off[j++] = p->fonts[k].end; }
    for (k = 0; k < p->nimages; k++) off[j++] = p->images[k].pos;
    if (utf8) {
        if (pf_utf16_offsets(p, off, all, n) != 0) { free(off); free(all); return -1; }
    } else {
        for (k = 0; k < n; k++) all[k] = (unsigned long)off[k];
    }
    free(off);
    u->cs = all;
    return 0;
}

#define CELL_S(u, k)  ((u)->cs[2 * (k)])
#define CELL_E(u, k)  ((u)->cs[2 * (k) + 1])

/* Color the text in r that is not part of a link. */
static void color_text(NSMutableAttributedString *as, NSRange r, NSColor *c) {
    unsigned long i = r.location, end = NSMaxRange(r);
    while (i < end) {
        NSRange lr;
        id link = [as attribute:NSLinkAttributeName atIndex:i longestEffectiveRange:&lr
                        inRange:NSMakeRange(i, end - i)];
        if (!link) [as addAttribute:NSForegroundColorAttributeName value:c range:lr];
        i = NSMaxRange(lr);
    }
}

static NSTextBlockVerticalAlignment valign_of(int v) {
    switch (v) {
    case PF_VALIGN_TOP: return NSTextBlockTopAlignment;
    case PF_VALIGN_BOTTOM: return NSTextBlockBottomAlignment;
    default: return NSTextBlockMiddleAlignment;
    }
}

static NSTextAlignment align_of(int a) {
    return a == PF_ALIGN_CENTER ? NSCenterTextAlignment
         : a == PF_ALIGN_RIGHT ? NSRightTextAlignment : NSLeftTextAlignment;
}

/* The NSTextTable for page table t, built on first use. */
static NSTextTable *table_for(const PfPage *p, int t, NSMutableArray *tables, float width) {
    id have = [tables objectAtIndex:t];
    const PfTable *pt = &p->tables[t];
    NSTextTable *tb;
    float tw = 0;
    if (have != [NSNull null]) return have;
    tb = [[[NSTextTable alloc] init] autorelease];
    [tb setNumberOfColumns:pt->ncols > 0 ? pt->ncols : 1];
    [tb setLayoutAlgorithm:NSTextTableAutomaticLayoutAlgorithm];
    [tb setCollapsesBorders:NO];
    [tb setHidesEmptyCells:NO];
    if (pt->width > 0) {
        [tb setValue:pt->width type:NSTextBlockAbsoluteValueType forDimension:NSTextBlockWidth];
        tw = pt->width;
    } else if (pt->width_pct > 0) {
        [tb setValue:pt->width_pct type:NSTextBlockPercentageValueType forDimension:NSTextBlockWidth];
        tw = width * pt->width_pct / 100.0f;
    }
    if (pt->border > 0) {
        [tb setWidth:pt->border type:NSTextBlockAbsoluteValueType forLayer:NSTextBlockBorder];
        [tb setBorderColor:[NSColor grayColor]];
    }
    if (pt->bgcolor >= 0) [tb setBackgroundColor:pf_layout_color(pt->bgcolor)];
    /* align=center: AppKit tables have no alignment, so center with
     * margins (exact for a percentage width, for the current window width
     * otherwise). Only for top-level tables: a nested one is placed by its cell. */
    if (pt->parent_cell < 0 && tw > 0 && tw < width &&
        (pt->align == PF_ALIGN_CENTER || pt->align == PF_ALIGN_RIGHT)) {
        float m = width - tw;
        if (pt->align == PF_ALIGN_CENTER) m /= 2;
        [tb setWidth:m type:NSTextBlockAbsoluteValueType forLayer:NSTextBlockMargin
                edge:NSMinXEdge];
    }
    [tables replaceObjectAtIndex:t withObject:tb];
    return tb;
}

static NSTextTableBlock *cell_block(const PfPage *p, int c, NSMutableArray *tables,
                                    NSMutableArray *blocks, float width) {
    id have = [blocks objectAtIndex:c];
    const PfCell *pc = &p->cells[c];
    const PfTable *pt = &p->tables[pc->table];
    NSTextTableBlock *b;
    int pad = pt->cellpadding >= 0 ? pt->cellpadding : 1;     /* HTML defaults */
    int spc = pt->cellspacing >= 0 ? pt->cellspacing : 2;
    if (have != [NSNull null]) return have;
    b = [[[NSTextTableBlock alloc] initWithTable:table_for(p, pc->table, tables, width)
                                     startingRow:pc->row rowSpan:pc->rowspan > 0 ? pc->rowspan : 1
                                  startingColumn:pc->col columnSpan:pc->colspan > 0 ? pc->colspan : 1]
            autorelease];
    [b setVerticalAlignment:valign_of(pc->valign)];
    [b setWidth:pad type:NSTextBlockAbsoluteValueType forLayer:NSTextBlockPadding];
    [b setWidth:spc / 2.0f type:NSTextBlockAbsoluteValueType forLayer:NSTextBlockMargin];
    if (pt->border > 0) {
        [b setWidth:1 type:NSTextBlockAbsoluteValueType forLayer:NSTextBlockBorder];
        [b setBorderColor:[NSColor grayColor]];
    }
    if (pc->width > 0)
        [b setValue:pc->width type:NSTextBlockAbsoluteValueType forDimension:NSTextBlockWidth];
    else if (pc->width_pct > 0)
        [b setValue:pc->width_pct type:NSTextBlockPercentageValueType forDimension:NSTextBlockWidth];
    if (pc->bgcolor >= 0) [b setBackgroundColor:pf_layout_color(pc->bgcolor)];
    else if (pt->bgcolor >= 0) [b setBackgroundColor:pf_layout_color(pt->bgcolor)];
    [blocks replaceObjectAtIndex:c withObject:b];
    return b;
}

NSArray *pf_layout_apply(NSMutableAttributedString *as, const PfPage *page, BOOL utf8,
                         float baseSize, float width) {
    NSMutableArray *images = [NSMutableArray array];
    NSString *str = [as string];
    unsigned long len = [str length];
    U16 u;
    unsigned long *al, *fo, *im;
    size_t k;
    NSColor *textColor = pf_layout_color(page->body.text);

    if (convert_offsets(page, utf8, &u) != 0) return images;
    al = u.cs + 2 * page->ncells;
    fo = al + 2 * page->naligns;
    im = fo + 2 * page->nfonts;

    [as beginEditing];

    /* 1. Text color: <body text>, then <font color> (inner fonts come
     * later: the renderer emits them as they close, so apply outer first by
     * sorting on range length, longest first). Links keep their colors. */
    {
        size_t n = page->nfonts, a, b;
        size_t *ord = n ? (size_t *)malloc(n * sizeof(size_t)) : NULL;
        if (textColor && len) color_text(as, NSMakeRange(0, len), textColor);
        if (ord || n == 0) {
            for (a = 0; a < n; a++) ord[a] = a;
            for (a = 1; a < n; a++) {      /* insertion sort: few fonts on a page */
                size_t x = ord[a];
                unsigned long lx = fo[2 * x + 1] - fo[2 * x];
                for (b = a; b > 0 && fo[2 * ord[b - 1] + 1] - fo[2 * ord[b - 1]] < lx; b--)
                    ord[b] = ord[b - 1];
                ord[b] = x;
            }
            for (a = 0; a < n; a++) {
                size_t f = ord[a];
                unsigned long s = fo[2 * f], e = fo[2 * f + 1];
                NSColor *c;
                if (e <= s || e > len) continue;
                if (page->fonts[f].size > 0) {
                    float pts = font_points(page->fonts[f].size, baseSize);
                    unsigned long i = s;
                    while (i < e) {   /* keep each run's face, change its size */
                        NSRange r;
                        NSFont *cur = [as attribute:NSFontAttributeName atIndex:i
                                      longestEffectiveRange:&r inRange:NSMakeRange(s, e - s)];
                        if (cur) {
                            NSFont *nf = [[NSFontManager sharedFontManager] convertFont:cur
                                                                                 toSize:pts];
                            if (nf) [as addAttribute:NSFontAttributeName value:nf range:r];
                        }
                        i = NSMaxRange(r);
                    }
                }
                if ((c = pf_layout_color(page->fonts[f].color)) != nil)
                    color_text(as, NSMakeRange(s, e - s), c);
            }
            free(ord);
        }
    }

    /* 2. Paragraphs: alignment, and the table cells they sit in. */
    if (len > 0) {
        unsigned long npara = 0, i = 0;
        unsigned long *pstart;
        int *inner;            /* innermost cell per paragraph, -1 none */
        int *alignv;           /* alignment per paragraph */
        unsigned long *alen;   /* length of the range that set it (smaller wins) */
        NSMutableArray *tables = [NSMutableArray array], *blocks = [NSMutableArray array];

        while (i < len) {   /* count paragraphs */
            NSRange pr = [str paragraphRangeForRange:NSMakeRange(i, 0)];
            npara++;
            i = NSMaxRange(pr) > i ? NSMaxRange(pr) : i + 1;
        }
        pstart = (unsigned long *)malloc((npara + 1) * sizeof(unsigned long));
        inner = (int *)malloc((npara + 1) * sizeof(int));
        alignv = (int *)malloc((npara + 1) * sizeof(int));
        alen = (unsigned long *)malloc((npara + 1) * sizeof(unsigned long));
        if (pstart && inner && alignv && alen) {
            unsigned long p = 0;
            i = 0;
            while (i < len && p < npara) {
                NSRange pr = [str paragraphRangeForRange:NSMakeRange(i, 0)];
                pstart[p] = pr.location;
                inner[p] = -1;
                alignv[p] = -1;
                alen[p] = (unsigned long)-1;
                p++;
                i = NSMaxRange(pr) > i ? NSMaxRange(pr) : i + 1;
            }
            npara = p;
            pstart[npara] = len;
            for (k = 0; k < page->ntables; k++) [tables addObject:[NSNull null]];
            for (k = 0; k < page->ncells; k++) [blocks addObject:[NSNull null]];

/* first paragraph index whose start >= x */
#define PARA_AT(x, out) do { unsigned long lo_ = 0, hi_ = npara;                 \
        while (lo_ < hi_) { unsigned long mid_ = (lo_ + hi_) / 2;                 \
            if (pstart[mid_] < (x)) lo_ = mid_ + 1; else hi_ = mid_; }            \
        (out) = lo_; } while (0)

            /* Cells, in document order: a nested cell starts after its outer
             * one, so it overwrites it. Its align is the paragraphs' default. */
            for (k = 0; k < page->ncells; k++) {
                unsigned long s = CELL_S(&u, k), e = CELL_E(&u, k), a, b;
                if (e <= s || e > len) continue;
                PARA_AT(s, a);
                for (b = a; b < npara && pstart[b] < e; b++) {
                    inner[b] = (int)k;
                    alignv[b] = page->cells[k].align;
                    alen[b] = e - s;
                }
            }
            /* <center>/<p align>: wins over a larger enclosing range, so
             * inside a cell only alignment written inside it counts (tables
             * reset alignment, as Netscape's did). */
            for (k = 0; k < page->naligns; k++) {
                unsigned long s = al[2 * k], e = al[2 * k + 1], a, b;
                if (e <= s || e > len) continue;
                PARA_AT(s, a);
                for (b = a; b < npara && pstart[b] < e; b++) {
                    if (inner[b] >= 0 && CELL_S(&u, inner[b]) > s) continue;   /* outside this cell */
                    if (e - s <= alen[b]) { alignv[b] = page->aligns[k].align; alen[b] = e - s; }
                }
            }
#undef PARA_AT
            for (i = 0; i < npara; i++) {
                NSMutableParagraphStyle *ps;
                NSRange pr = NSMakeRange(pstart[i], pstart[i + 1] - pstart[i]);
                if (pr.length == 0 || (inner[i] < 0 && alignv[i] < 0)) continue;
                ps = [[[NSParagraphStyle defaultParagraphStyle] mutableCopy] autorelease];
                if (alignv[i] >= 0) [ps setAlignment:align_of(alignv[i])];
                if (inner[i] >= 0) {
                    NSMutableArray *chain = [NSMutableArray array];
                    int c = inner[i], guard = 0;
                    while (c >= 0 && c < (int)page->ncells && guard++ < 64) {
                        [chain insertObject:cell_block(page, c, tables, blocks, width) atIndex:0];
                        c = page->tables[page->cells[c].table].parent_cell;
                    }
                    [ps setTextBlocks:chain];
                }
                [as addAttribute:NSParagraphStyleAttributeName value:ps range:pr];
            }
            /* Shrink-to-fit narrow columns. AppKit's automatic table layout
             * splits width-less columns evenly; Netscape sized them to their
             * content. A short one-line cell (a rank number, a label) gets
             * its measured width, so the wide columns get the rest. */
            for (k = 0; k < page->ncells; k++) {
                const PfCell *pc = &page->cells[k];
                NSTextTableBlock *b = [blocks objectAtIndex:k];
                unsigned long s0 = CELL_S(&u, k), e0 = CELL_E(&u, k), j;
                NSMutableAttributedString *sub;
                float w, pad;
                BOOL oneLine = YES;
                if ((id)b == [NSNull null] || pc->width > 0 || pc->width_pct > 0 ||
                    (pc->colspan > 1 && e0 - s0 > 1) ||   /* a spanning cell only when empty */
                    e0 <= s0 || e0 > len || e0 - s0 > 80)
                    continue;
                for (j = s0; j < e0 - 1; j++) {
                    unichar ch = [str characterAtIndex:j];
                    if (ch == '\n' || ch == 0x2028 || ch == 0xFFFC) { oneLine = NO; break; }
                }
                if (!oneLine) continue;
                sub = [[as attributedSubstringFromRange:NSMakeRange(s0, e0 - s0)] mutableCopy];
                [sub removeAttribute:NSParagraphStyleAttributeName
                               range:NSMakeRange(0, [sub length])];
                w = [sub size].width;
                [sub release];
                pad = [b widthForLayer:NSTextBlockPadding edge:NSMinXEdge] +
                      [b widthForLayer:NSTextBlockPadding edge:NSMaxXEdge];
                if (w >= 0 && w < width * 0.25f)
                    [b setValue:w + pad + 4 type:NSTextBlockAbsoluteValueType
                   forDimension:NSTextBlockWidth];
            }
        }
        free(pstart);
        free(inner);
        free(alignv);
        free(alen);
    }

    /* 3. Images: a blank of the right size now, the picture when it comes. */
    for (k = 0; k < page->nimages; k++) {
        unsigned long pos = im[k];
        const PfImage *pi = &page->images[k];
        NSString *src;
        NSRange r;
        if (pos >= len || [str characterAtIndex:pos] != 0xFFFC) continue;
        r = NSMakeRange(pos, 1);
        [as addAttribute:NSAttachmentAttributeName
                   value:[attachment_string(blank_image(pi->width, pi->height))
                             attribute:NSAttachmentAttributeName atIndex:0 effectiveRange:NULL]
                   range:r];
        [as removeAttribute:NSUnderlineStyleAttributeName range:r];
        if (pi->alt && pi->alt[0]) {
            NSString *alt = [NSString stringWithUTF8String:pi->alt];
            if (alt) [as addAttribute:NSToolTipAttributeName value:alt range:r];
        }
        src = pi->src ? [NSString stringWithUTF8String:pi->src] : nil;
        if (!src) continue;
        [images addObject:[NSDictionary dictionaryWithObjectsAndKeys:
                              [NSNumber numberWithUnsignedLong:pos], @"pos",
                              src, @"src",
                              [NSNumber numberWithInt:pi->width], @"w",
                              [NSNumber numberWithInt:pi->height], @"h", nil]];
    }

    [as endEditing];
    free(u.cs);
    return images;
}
