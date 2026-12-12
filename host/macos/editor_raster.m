#import "editor_raster.h"
#import <AppKit/AppKit.h>
#import <CoreText/CoreText.h>
#include "../../main/candidate_wire.h"

enum { Width = CANDIDATE_STRIP_WIDTH, Height = CANDIDATE_STRIP_HEIGHT, Stride = Width / 8 };

static NSFont *displayFont(CGFloat size)
{
    return [NSFont fontWithName:@"NotoSansJP-Regular" size:size] ?:
           [NSFont systemFontOfSize:size weight:NSFontWeightRegular];
}

static NSRange textRange(NSValue *value, NSUInteger length)
{
    if (!value) return NSMakeRange(0, 0);
    NSRange range = value.rangeValue;
    if (range.location > length) return NSMakeRange(0, 0);
    return NSMakeRange(range.location, MIN(range.length, length - range.location));
}

static NSRange rangeInLine(NSRange span, NSRange line)
{
    NSRange part=NSIntersectionRange(span,line);
    return part.length ? NSMakeRange(part.location-line.location,part.length) : NSMakeRange(0,0);
}

static int drawEditorLine(CGContextRef ctx, NSString *text, NSRange range, NSUInteger caret,
                           NSRange selection, NSRange marked, BOOL showCaret)
{
    const CGFloat height=CANDIDATE_CONTEXT_HEIGHT, bottom=Height-height, fontSize=30;
    NSString *content=[[text substringWithRange:range] stringByReplacingOccurrencesOfString:@"\t" withString:@" "];
    selection=rangeInLine(selection,range);
    marked=rangeInLine(marked,range);
    NSDictionary *style=@{NSFontAttributeName:displayFont(fontSize), NSForegroundColorAttributeName:NSColor.whiteColor};
    NSMutableAttributedString *attributed=[[NSMutableAttributedString alloc] initWithString:content attributes:style];
    if (selection.length)
        [attributed addAttribute:NSForegroundColorAttributeName value:NSColor.blackColor range:selection];
    // A run boundary at either end of the composition lets us underline each
    // affected visual run, including runs separated by bidirectional text.
    if (marked.length)
        [attributed addAttribute:@"FlickMarkedRange" value:@YES range:marked];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)attributed);
    CGFloat caretX = CTLineGetOffsetForStringIndex(line, (CFIndex)caret, NULL);
    CGFloat width = MAX(caretX, (CGFloat)CTLineGetTypographicBounds(line,NULL,NULL,NULL));
    const CGFloat margin = 6, usable = Width - margin * 2 - 2;
    CGFloat scroll = MIN(MAX(0, caretX - usable/2), MAX(0, width - usable));
    CGFloat left = margin - floor(scroll);
    CGFloat baseline=bottom+round((height-fontSize)/2 + fontSize*0.16);
    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, CGRectMake(margin-1, bottom, usable+4, height));
    CFArrayRef runs = CTLineGetGlyphRuns(line);
    for (CFIndex i=0; i<CFArrayGetCount(runs); ++i) {
        CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs,i);
        CFRange r = CTRunGetStringRange(run);
        if (r.location < 0 || !CTRunGetGlyphCount(run)) continue;
        BOOL selected = NSLocationInRange((NSUInteger)r.location,selection);
        BOOL composing = NSLocationInRange((NSUInteger)r.location,marked);
        if (!selected && !composing) continue;
        CGPoint first;
        CTRunGetPositions(run,CFRangeMake(0,1),&first);
        CGFloat x = floor(left + first.x);
        CGFloat advance = ceil(CTRunGetTypographicBounds(run,CFRangeMake(0,0),NULL,NULL,NULL));
        CGContextSetGrayFillColor(ctx,1,1);
        if (selected) CGContextFillRect(ctx,CGRectMake(x,bottom+1,advance,height-2));
        if (composing) CGContextFillRect(ctx,CGRectMake(x,bottom+1,advance,1));
    }
    CGContextSetTextPosition(ctx,left,baseline);
    CTLineDraw(line,ctx);
    CGFloat x=round(left+caretX);
    if(showCaret) {
        CGContextSetGrayFillColor(ctx,0,1);
        CGContextFillRect(ctx,CGRectMake(x-1,bottom+2,4,height-4));
        CGContextSetGrayFillColor(ctx,1,1);
        CGContextFillRect(ctx,CGRectMake(x,bottom+2,2,height-4));
    }
    CGContextRestoreGState(ctx);
    CFRelease(line);
    return (int)x;
}

static int drawEditor(CGContextRef ctx, NSDictionary *context)
{
    NSString *text=context[@"text"];
    if (!text || !context[@"caret"]) return -1;
    NSUInteger caret=MIN(text.length,[context[@"caret"] unsignedIntegerValue]);
    NSRange selection=textRange(context[@"selected"],text.length), marked=textRange(context[@"marked"],text.length);
    NSCharacterSet *breaks=NSCharacterSet.newlineCharacterSet;
    // Treat CRLF as one break even if a client places its caret between the halves.
    if (caret && caret<text.length && [text characterAtIndex:caret-1]=='\r' && [text characterAtIndex:caret]=='\n') ++caret;
    NSRange last=[text rangeOfCharacterFromSet:breaks options:NSBackwardsSearch range:NSMakeRange(0,caret)];
    NSUInteger start=last.location==NSNotFound ? 0 : NSMaxRange(last);
    NSRange next=[text rangeOfCharacterFromSet:breaks options:0 range:NSMakeRange(caret,text.length-caret)];
    NSUInteger end=next.location==NSNotFound ? text.length : next.location;
    return drawEditorLine(ctx,text,NSMakeRange(start,end-start),caret-start,selection,marked,![context[@"history"] boolValue]);
}

static void drawCandidates(CGContextRef ctx, NSArray<NSDictionary *> *rows)
{
    if (!rows.count) return;
    NSDictionary *style = @{NSFontAttributeName:displayFont(36),NSForegroundColorAttributeName:NSColor.whiteColor};
    CTLineRef ellipsis = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)
        [[NSAttributedString alloc] initWithString:@"…" attributes:style]);
    const CGFloat slot = Width / 3;
    for (NSUInteger i=0; i<MIN(rows.count,3u); ++i) {
        CTLineRef full = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)
            [[NSAttributedString alloc] initWithString:rows[i][@"text"] attributes:style]);
        CTLineRef line = CTLineCreateTruncatedLine(full,slot-12,kCTLineTruncationEnd,ellipsis);
        if (line) {
            CGFloat width = CTLineGetTypographicBounds(line,NULL,NULL,NULL);
            CGContextSetTextPosition(ctx,slot*i+(slot-width)/2,19);
            CTLineDraw(line,ctx);
            if ([rows[i][@"selected"] boolValue]) {
                CGContextSetGrayFillColor(ctx,1,1);
                CGContextFillRect(ctx,CGRectMake(slot*i+(slot-width)/2,8,width,3));
            }
            CFRelease(line);
        }
        if (i) {
            CGContextSetGrayFillColor(ctx,0.8,1);
            CGContextFillRect(ctx,CGRectMake(slot*i,14,1,36));
        }
        CFRelease(full);
    }
    CFRelease(ellipsis);
}

static NSData *raster(NSDictionary *context, NSArray<NSDictionary *> *rows, int *caretX)
{
    uint8_t gray[Width*Height] = {0}, bits[Stride*Height] = {0};
    CGColorSpaceRef color = CGColorSpaceCreateDeviceGray();
    CGContextRef ctx = CGBitmapContextCreate(gray,Width,Height,8,Width,color,kCGImageAlphaNone);
    CGColorSpaceRelease(color);
    if (!ctx) return nil;
    int caret=drawEditor(ctx,context);
    if (caretX) *caretX=caret;
    drawCandidates(ctx,rows);
    CGContextRelease(ctx);
    for (NSUInteger y=0; y<Height; ++y)
        for (NSUInteger x=0; x<Width; ++x)
            if (gray[y*Width+x] >= 100) bits[y*Stride+x/8] |= 0x80u >> (x%8);
    return [NSData dataWithBytes:bits length:sizeof(bits)];
}

NSData *FlickEditorRaster(NSDictionary *context, NSArray<NSDictionary *> *rows)
{
    return raster(context,rows,NULL);
}

// Reading windows overlap at their ends so a wide glyph never disappears between swipes.
static void appendReadingWindows(NSMutableArray<NSString *> *pages,NSString *line,BOOL current)
{
    NSMutableArray<NSNumber *> *ends=[NSMutableArray arrayWithObject:@0];
    [line enumerateSubstringsInRange:NSMakeRange(0,line.length)
                            options:NSStringEnumerationByComposedCharacterSequences | NSStringEnumerationSubstringNotRequired
                         usingBlock:^(NSString *word,NSRange range,NSRange enclosing,BOOL *stop) {
        (void)word;(void)enclosing;(void)stop;[ends addObject:@(NSMaxRange(range))];
    }];
    NSUInteger end=ends.count-1;
    for(;;) {
        NSUInteger start=end>20 ? end-20 : 0;
        if(!current) {
            NSUInteger from=ends[start].unsignedIntegerValue,to=ends[end].unsignedIntegerValue;
            [pages addObject:[line substringWithRange:NSMakeRange(from,to-from)]];
        }
        if(!start) break;
        current=NO;
        end-=16;
    }
}

static NSData *inlinePage(NSDictionary *context, uint32_t field,unsigned wanted,BOOL preload)
{
    int x=-1;
    NSMutableData *frame=[raster(context,@[],&x) mutableCopy];
    uint8_t *bits=frame.mutableBytes;
    NSRange selection=textRange(context[@"selected"],[context[@"text"] length]);
    if (!bits || !field || x<0) return frame;
    if (selection.length) {
        // Insertion replaces the selection. Preserve the idle view in the first row.
        NSString *surrounding=[context[@"text"] stringByReplacingCharactersInRange:selection withString:@""];
        NSDictionary *collapsed=@{@"text":surrounding,@"caret":@(selection.location)};
        NSData *line=raster(collapsed,@[],&x);
        if (!line || x<0) return frame;
        memcpy(bits+INLINE_LINE_BYTES,line.bytes,INLINE_LINE_BYTES);
    }
    if (x<1 || x+2>=Width) return frame;
    uint8_t *tag=bits+INLINE_TAG_OFFSET;
    memcpy(tag,INLINE_TAG,4);
    candidate_put32(tag+4,field);
    tag[8]=x; tag[9]=x>>8; tag[10]=selection.length!=0;
    // Store preceding lines as compressed display pixels in the unused band.
    // Older firmware still reads the normal row and insertion geometry.
    NSString *text=context[@"text"];
    NSUInteger caret=selection.length ? selection.location : [context[@"caret"] unsignedIntegerValue];
    NSString *prefix=[text substringToIndex:MIN(caret,text.length)];
    prefix=[prefix stringByReplacingOccurrencesOfString:@"\r\n" withString:@"\n"];
    NSArray<NSString *> *lines=[prefix componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet];
    NSMutableArray<NSString *> *pages=[NSMutableArray new];
    for(NSInteger i=(NSInteger)lines.count-1;i>=0;--i)
        appendReadingWindows(pages,lines[i],i==(NSInteger)lines.count-1);
    uint8_t *nav=bits+INLINE_NAV_OFFSET;
    memcpy(nav,INLINE_NAV,4);
    nav[4]=MIN((NSUInteger)255,pages.count);
    if(wanted && nav[4]) {
        unsigned page=MIN(wanted,nav[4]);
        NSString *s=pages[page-1];
        NSData *row=raster(@{@"text":s,@"caret":@(s.length),@"history":@YES},@[],NULL);
        if(row) {
            nav[5]=page;
            nav[6]=!selection.length;
            memcpy(bits+nav[6]*INLINE_LINE_BYTES,row.bytes,INLINE_LINE_BYTES);
        }
        return frame;
    }
    // NAV2-capable firmware asks for history by page. A normal update needs
    // only the current line. Keep the eager format for the legacy entry point.
    if (!preload) return frame;
    size_t at=(1u+tag[10])*INLINE_LINE_BYTES;
    for(NSString *s in pages) {
        if(at+2>=INLINE_NAV_OFFSET || tag[11]>=8) break;
        NSData *row=raster(@{@"text":s,@"caret":@(s.length),@"history":@YES},@[],NULL);
        if(!row) break;
        size_t n=candidate_pack(row.bytes,INLINE_LINE_BYTES,bits+at+2,INLINE_NAV_OFFSET-at-2);
        if(!n) break;
        bits[at]=n; bits[at+1]=n>>8; at+=2+n; ++tag[11];
    }
    return frame;
}

NSData *FlickInlineEditorPage(NSDictionary *context,uint32_t field,unsigned page)
{
    return inlinePage(context,field,page,NO);
}

NSData *FlickInlineEditorRaster(NSDictionary *context,uint32_t field)
{
    return inlinePage(context,field,0,YES);
}
