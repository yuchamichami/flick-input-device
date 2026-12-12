#import "../host/macos/live_input.m"
#include "../main/candidate_strip.h"
#include <assert.h>
extern void test_connect(hid_route_t route);
extern void test_packet_delay(unsigned us);

@interface SlowMemo : FlickMemo
@property(nonatomic) int remaining;
@end
@implementation SlowMemo
- (BOOL)focused { return YES; }
- (BOOL)apply:(NSString *)word draft:(BOOL)preview cookie:(uint32_t)c sequence:(uint16_t)s
{
    if (self.remaining) { self.remaining--;return NO; }
    return [super apply:word draft:preview cookie:c sequence:s];
}
@end
static void tick(LiveReceiver *r)
{
    if(r.field)[r focus:r.field.target owner:r.field.owner];
    dispatch_sync(r.queue,^{[r tick];});
    [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.014]];
    dispatch_sync(r.queue,^{});
}
static void session(hid_route_t route,id target,pid_t pid)
{
    test_connect(route);
    LiveReceiver *r=[LiveReceiver new];
    [r focus:target owner:pid];tick(r);tick(r);
    uint32_t key=device_link_field();
    assert(key && key==r.field.cookie);
    BOOL memo=[target isKindOfClass:SlowMemo.class];
    if (memo && route==HID_ROUTE_USB) {
        // Emulate a slow display transfer. A draft must get through while the
        // first frame is still in flight, not after its final packet.
        uint32_t gen=candidate_hid_invalidate();
        NSData *image=FlickInlineEditorPage(@{@"text":@"長いテキストで描画中の優先度を確認します",@"caret":@16},key,0);
        assert(image.length==CANDIDATE_STRIP_BYTES);
        test_packet_delay(1100);
        assert(!candidate_hid_stream(image.bytes,key,gen));
        device_link_preview(key,"先");
        uint16_t seq;bool preview;uint8_t bytes[DEVICE_TEXT_MAX+1];
        assert(device_hid_text(key,true,0,&preview,&seq,bytes) && preview && !strcmp((char *)bytes,"先"));
        test_packet_delay(0);
        bool done=false;
        for(int i=0;i<10 && !done;i++)done=candidate_hid_stream(image.bytes,key,gen);
        uint8_t frame[CANDIDATE_STRIP_BYTES];uint32_t version=0,action=0;bool shown,enabled;
        assert(done && candidate_snapshot(&version,&action,&shown,&enabled,frame));
        assert(shown && !memcmp(frame,image.bytes,sizeof frame));
        [r focus:nil owner:0];[r focus:target owner:pid];tick(r);tick(r);
        key=device_link_field();
        assert(key && key==r.field.cookie);
        puts("PASS USB: received a draft inside a slow frame, resumed to byte-exact completion");
    }
    NSString *(^value)(void)=^{
        if (memo) return ((SlowMemo *)target).view.string;
        NSDictionary *ctx=FlickLocalDisplayContext();
        assert([ctx[@"field"] isEqual:target]);return (NSString *)ctx[@"text"];
    };
    if (memo) ((SlowMemo *)target).remaining=1;
    device_link_preview(key,"か");tick(r);
    if (memo) {
        assert(r.failed);
        [NSThread sleepForTimeInterval:0.055]; tick(r);
    }
    assert([value() isEqual:@"前🙂か後"]);
    [r focus:nil owner:pid];tick(r);assert(!device_link_field());
    [r focus:target owner:pid];tick(r);
    assert(device_link_field()==key && [value() isEqual:@"前🙂か後"]);
    for(NSString *text in @[@"かな",@"か",@"",@"が",@"がっ",@"がっこう",@"学校",@"学校です"]) {
        device_link_preview(key,text.UTF8String);tick(r);
        assert(([value() isEqual:[NSString stringWithFormat:@"前🙂%@後",text]]));
    }
    assert(device_link_enqueue(key,"学校です"));tick(r);
    assert(device_link_pending());tick(r); // ACK dropped by transport fixture
    assert(!device_link_pending() && [value() isEqual:@"前🙂学校です後"]);
    for(NSString *text in @[@"\n",@"\nこ",@"\nこれ",@"\nコレ"]) {
        device_link_preview(key,text.UTF8String);tick(r);
        assert([value() isEqual:[@"前🙂学校です" stringByAppendingString:[text stringByAppendingString:@"後"]]]);
    }
    assert(device_link_enqueue(key,"\nコレ"));tick(r);
    assert(!device_link_pending() && [value() isEqual:@"前🙂学校です\nコレ後"]);
    if (memo) {
        // The next word starts while the old commit is still queued. A busy
        // host can miss every intermediate preview, even the conversion.
        NSMutableString *expected=[@"前🙂学校です\nコレ" mutableCopy];
        for (int i=0;i<20;i++) {
            device_link_preview(key,"か");tick(r);
            device_link_preview(key,"かな");
            device_link_preview(key,"仮名");
            assert(device_link_enqueue(key,"仮名"));
            device_link_preview(key,"に");
            device_link_preview(key,"にゅうりょく");
            device_link_preview(key,"入力です");
            tick(r);tick(r);
            [expected appendString:@"仮名入力です"];
            assert(!device_link_pending() && [value() isEqual:[expected stringByAppendingString:@"後"]]);
            assert(device_link_enqueue(key,"入力です"));tick(r);
            assert(!device_link_pending() && [value() isEqual:[expected stringByAppendingString:@"後"]]);
        }
        printf("PASS %s: 20 continuous phrases, coalesced previews and back-to-back commits\n",
               route==HID_ROUTE_USB?"USB":"BLE");
    }
    device_link_preview(key,"か");tick(r);
    if (memo) {
        [((SlowMemo *)target).view setSelectedRange:NSMakeRange(0,0)];
    } else {
        assert(FlickInsertDeviceText(target,@"外"));
    }
    NSString *s=[value() copy];
    device_link_preview(key,"かな");tick(r);
    assert([value() isEqual:s] && r.failed);
    printf("PASS %s %s: first and subsequent kana, transient loss, conversion, delete, ACK retry, newline, external edit\n",
        route==HID_ROUTE_USB?"USB":"BLE",memo?"private memo":"native editor");
}
int main(int argc,const char **argv)
{
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        if(argc==2){
            NSRunningApplication *prev=NSWorkspace.sharedWorkspace.frontmostApplication;
            NSTask *test=[NSTask new];test.executableURL=[NSURL fileURLWithPath:@(argv[1])];test.arguments=@[@"--editor"];
            assert([test launchAndReturnError:nil]);
            @try {
                id f=nil;
                for(int i=0;i<80 && !(f=FlickFocusedInsertionField(test.processIdentifier));++i)usleep(30000);
                if(!f)return 2;
                [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.25]];
                session(HID_ROUTE_USB,f,test.processIdentifier);
            } @finally {
                if(NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier==test.processIdentifier)
                    [prev activateWithOptions:0];
                [test terminate];
            }
        }else for(int i=1;i<=2;i++){
            SlowMemo *m=[SlowMemo new];m.view.string=@"前🙂後";m.view.selectedRange=NSMakeRange(3,0);
            session((hid_route_t)i,m,getpid());
        }
    }
    return 0;
}
