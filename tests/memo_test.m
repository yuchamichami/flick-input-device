#import "../host/macos/flick_memo.h"
#import "../host/macos/editor_raster.h"
#import "../main/candidate_wire.h"
#include <assert.h>

// Exercise a private, offscreen Cocoa view. No Accessibility permission, global
// keystrokes, focus changes, or interaction with the user's windows.
@interface TestMemo : FlickMemo
@property BOOL key;
@end
@implementation TestMemo
- (BOOL)focused { return self.key; }
@end

int main(void)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        TestMemo *memo=[TestMemo new];
        memo.key=YES;
        memo.view.string=@"前🙂後";
        memo.view.selectedRange=NSMakeRange(3,0);
        NSData *initial=FlickInlineEditorPage(memo.context,17,0);
        uint16_t seq=0;
        for (NSString *word in @[@"が",@"がっこう",@"学校",@"学校です",@"",@"学校です"]) {
            assert([memo apply:word draft:YES cookie:17 sequence:++seq]);
            assert(([memo.view.string isEqual:[NSString stringWithFormat:@"前🙂%@後",word]]));
            assert([FlickInlineEditorPage(memo.context,17,0) isEqual:initial]);
        }
        ++seq;
        assert([memo apply:@"学校です" draft:NO cookie:17 sequence:seq]);
        assert([memo apply:@"学校です" draft:NO cookie:17 sequence:seq]);
        assert([memo.view.string isEqual:@"前🙂学校です後"]);
        assert(![FlickInlineEditorPage(memo.context,17,0) isEqual:initial]);
        assert([memo apply:@"\n今日" draft:NO cookie:17 sequence:++seq]);
        memo.key=NO;
        assert(![memo apply:@"禁止" draft:NO cookie:17 sequence:++seq]);
        memo.key=YES;
        assert([memo apply:@"です" draft:YES cookie:17 sequence:++seq]);
        memo.view.selectedRange=NSMakeRange(0,0);
        assert(![memo apply:@"禁止" draft:NO cookie:17 sequence:++seq]);
        assert([memo.view.string isEqual:@"前🙂学校です\n今日です後"]);
        puts("PASS: private memo, Unicode replacement, single commit, newline, erase, lost focus and moved caret");
    }
}
