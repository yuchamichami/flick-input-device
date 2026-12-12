#import "flick_memo.h"

@implementation FlickMemo {
    NSString *_before, *_after, *_draft;
    uint32_t _lastCookie;
    uint16_t _lastCommit;
}
- (instancetype)init
{
    if ((self=[super init])) {
        _window=[[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,660,360)
            styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskResizable|
                      NSWindowStyleMaskMiniaturizable backing:NSBackingStoreBuffered defer:NO];
        _window.releasedWhenClosed=NO;
        _window.title=@"Flick メモ　（終了時に消去）";
        _window.contentMinSize=NSMakeSize(360,160);
        [_window center];
        NSScrollView *scroll=[[NSScrollView alloc] initWithFrame:_window.contentView.bounds];
        scroll.hasVerticalScroller=YES;
        scroll.autohidesScrollers=YES;
        _view=[[NSTextView alloc] initWithFrame:scroll.contentView.bounds];
        _view.autoresizingMask=NSViewWidthSizable;
        _view.verticallyResizable=YES;
        _view.horizontallyResizable=NO;
        _view.maxSize=NSMakeSize(CGFLOAT_MAX,CGFLOAT_MAX);
        _view.textContainer.containerSize=NSMakeSize(scroll.contentSize.width,CGFLOAT_MAX);
        _view.textContainer.widthTracksTextView=YES;
        _view.richText=NO;
        _view.font=[NSFont fontWithName:@"NotoSansJP-Regular" size:30] ?: [NSFont systemFontOfSize:30];
        _view.textContainerInset=NSMakeSize(24,22);
        _view.automaticTextReplacementEnabled=NO;
        _view.automaticSpellingCorrectionEnabled=NO;
        _view.automaticQuoteSubstitutionEnabled=NO;
        scroll.documentView=_view;
        _window.contentView=scroll;
    }
    return self;
}
- (void)open
{
    [_window makeFirstResponder:_view];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}
- (BOOL)focused
{
    return NSApp.active && _window.keyWindow && _window.firstResponder==_view;
}
- (void)endSession
{
    _before=nil; _after=nil; _draft=nil;
}
- (BOOL)unchanged
{
    return _draft && [_view.string isEqual:[NSString stringWithFormat:@"%@%@%@",_before,_draft,_after]]
        && NSEqualRanges(_view.selectedRange,NSMakeRange(_before.length+_draft.length,0));
}
- (NSDictionary *)context
{
    if ([self unchanged])
        return @{@"field":self,@"text":[_before stringByAppendingString:_after],@"caret":@(_before.length)};
    NSRange range=_view.selectedRange;
    NSMutableDictionary *ctx=[@{@"field":self,@"text":[_view.string copy],@"caret":@(range.location)} mutableCopy];
    if (range.length) ctx[@"selected"]=[NSValue valueWithRange:range];
    if (_view.hasMarkedText) ctx[@"marked"]=[NSValue valueWithRange:_view.markedRange];
    return ctx;
}
- (BOOL)apply:(NSString *)word draft:(BOOL)draft cookie:(uint32_t)cookie sequence:(uint16_t)seq
{
    if (!word || !cookie || !seq || !self.focused || _view.hasMarkedText) return NO;
    if (!draft && _lastCookie==cookie && _lastCommit==seq) return YES;
    if (_draft && !self.unchanged) {
        // The user moved the caret or edited the draft with another keyboard.
        if (!draft || !word.length) _draft=nil;
        return NO;
    }
    NSRange range=_view.selectedRange;
    if (_draft) range=NSMakeRange(_before.length,_draft.length);
    else {
        if (draft && range.length) return NO;
        _before=[_view.string substringToIndex:range.location];
        _after=[_view.string substringFromIndex:NSMaxRange(range)];
    }
    if (![_draft isEqual:word]) {
        [_view insertText:word replacementRange:range];
        [_view scrollRangeToVisible:_view.selectedRange];
    }
    _draft=[word copy];
    BOOL ok=self.unchanged;
    if (!draft || !word.length || !ok) _draft=nil;
    if (!draft && ok) { _lastCookie=cookie; _lastCommit=seq; }
    return ok;
}
@end
