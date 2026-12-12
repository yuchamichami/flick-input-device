#define main receiver_application_main
#import "../host/macos/candidate_mirror.m"
#undef main
#include "../main/candidate_strip.h"
#include <assert.h>
extern void test_connect(hid_route_t route);

@interface PrivateMemo : FlickMemo
@end
@implementation PrivateMemo
- (BOOL)focused { return YES; }
@end

static void step(CandidateOutput *output, FlickMemo *memo)
{
    [output submit:@[] context:memo.context owner:getpid() token:19];
    dispatch_sync(output.queue,^{});
    [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.025]];
    dispatch_sync(output.queue,^{});
}
static void exercise(hid_route_t route)
{
    test_connect(route);
    PrivateMemo *memo=[PrivateMemo new];
    memo.view.string=@"前🙂後";
    memo.view.selectedRange=NSMakeRange(3,0);
    CandidateOutput *output=[CandidateOutput new];
    for(int i=0;i<3;i++) step(output,memo);
    uint32_t cookie=device_link_field();
    assert(cookie && cookie==output.fieldCookie);
    for (NSString *word in @[@"が",@"がっこう",@"学校",@"学校です"]) {
        device_link_preview(cookie,word.UTF8String);
        step(output,memo);
        assert(([memo.view.string isEqual:[NSString stringWithFormat:@"前🙂%@後",word]]));
    }
    assert(device_link_enqueue(cookie,"学校です"));
    step(output,memo);
    assert(device_link_queued()==1); // the first ACK was deliberately lost
    step(output,memo);
    assert(device_link_queued()==0 && [memo.view.string isEqual:@"前🙂学校です後"]);
    step(output,memo);
    uint32_t version=0,action=0;bool visible,enabled;
    uint8_t frame[CANDIDATE_STRIP_BYTES];
    assert(candidate_snapshot(&version,&action,&visible,&enabled,frame) && visible);
    assert(!memcmp(frame,FlickInlineEditorPage(memo.context,cookie,0).bytes,sizeof frame));
    candidate_set_route(HID_ROUTE_NONE);
    for(int i=0;i<3;i++) step(output,memo);
    assert(candidate_hid_connection()==FLICK_WAITING);
    candidate_set_route(route);
    [NSThread sleepForTimeInterval:0.2];
    for(int i=0;i<3;i++) step(output,memo);
    assert(device_link_field()==cookie && candidate_hid_connection()!=FLICK_WAITING);
    assert(candidate_snapshot(&version,&action,&visible,&enabled,frame) && visible);
    assert(!memcmp(frame,FlickInlineEditorPage(memo.context,cookie,0).bytes,sizeof frame));
    // An offline draft must wait for the arrow even after permission is restored.
    candidate_drop(route);
    device_link_preview(0,"メモ");
    assert(device_link_status(0,true)==LINK_NO_RECEIVER);
    assert(!device_link_enqueue(device_link_field(),"メモ"));
    for(int i=0;i<3;i++) step(output,memo);
    assert(device_link_status(0,true)==LINK_MANUAL && !device_link_queued());
    assert([memo.view.string isEqual:@"前🙂学校です後"]);
    assert(device_link_enqueue(device_link_field(),"メモ"));
    for(int i=0;i<3;i++) step(output,memo);
    assert(!device_link_queued() && [memo.view.string isEqual:@"前🙂学校ですメモ後"]);
    if (route==HID_ROUTE_USB) {
        // No new editor snapshots. The independent poll must still fetch
        // the latest preview without blocking the main thread.
        [output submit:@[] context:memo.context owner:getpid() token:19];
        dispatch_sync(output.queue,^{});
        device_link_preview(cookie,"テスト");
        [output setFastInput:YES];
        [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.085]];
        [output setFastInput:NO];
        dispatch_sync(output.queue,^{});
        assert([memo.view.string isEqual:@"前🙂学校ですメモテスト後"]);
        device_link_preview(cookie,"");
        // The last timer tick can still be inside the 8 ms coalescing window.
        for(int i=0;i<2;i++) step(output,memo);
        assert([memo.view.string isEqual:@"前🙂学校ですメモ後"]);
        puts("PASS: USB previews continue between editor snapshots");
    }
    printf("PASS: %s pending draft needs explicit Send after receiver returns, delivered once\n",
           route==HID_ROUTE_USB ? "USB" : "BLE");
    printf("PASS: simulated %s live draft, conversion, lost ACK, single commit and full redraw after wake\n",
           route==HID_ROUTE_USB ? "USB" : "BLE");
}
int main(void)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        exercise(HID_ROUTE_USB);
        exercise(HID_ROUTE_BLE);
    }
}
