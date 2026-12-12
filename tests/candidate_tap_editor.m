#import "../host/macos/editor_context.m"
#import "../host/macos/typing_choices.h"
#import "../host/macos/editor_raster.h"
#include "candidate_strip.h"
#include "flick.h"
#include "ui_layout.h"
#include <assert.h>

// Exercise the shipping gesture, frame decoder, action payload and Cocoa editor
// against a dedicated application. Only the physical transport is looped back.
static uint8_t report[CANDIDATE_ACTION_BYTES];
static hid_route_t reportRoute;
int64_t esp_timer_get_time(void) { return 10000; }
bool hid_candidate_publish(hid_route_t route,const uint8_t *p)
{
    memcpy(report,p,sizeof(report)); reportRoute=route;
    return true;
}
static id findEditor(id node,int depth)
{
    if ([axRead(node,@"AXRole") isEqual:@"AXTextArea"] && plainEditor(node)) return node;
    if (depth) for (id child in axRead(node,@"AXChildren")) {
        id field=findEditor(child,depth-1);
        if (field) return field;
    }
    return nil;
}
static NSDictionary *readEditor(id field)
{
    NSMutableDictionary *e=[fieldSnapshot(field) mutableCopy];
    e[@"field"]=field;
    return e;
}
static void tapSlot(NSData *raster,hid_route_t route,uint32_t token,unsigned slot)
{
    assert(raster.length==CANDIDATE_STRIP_BYTES);
    candidate_set_route(route);
    uint16_t crc=candidate_crc16(raster.bytes,raster.length);
    uint8_t start[CANDIDATE_PAYLOAD]={CANDIDATE_BEGIN_EDITOR,1,CANDIDATE_RAW};
    start[3]=(uint8_t)raster.length; start[4]=raster.length>>8;
    start[5]=(uint8_t)crc; start[6]=crc>>8;
    candidate_put32(start+7,token); start[11]=CANDIDATE_HAS_CHOICES;
    candidate_receive(route,start,sizeof(start));
    for (NSUInteger at=0;at<raster.length;at+=CANDIDATE_CHUNK) {
        uint8_t packet[CANDIDATE_PAYLOAD]={(at/CANDIDATE_CHUNK)%CANDIDATE_CHUNK_MOD,1};
        memcpy(packet+2,(const uint8_t *)raster.bytes+at,MIN(CANDIDATE_CHUNK,raster.length-at));
        candidate_receive(route,packet,sizeof(packet));
    }
    uint32_t version=0, action_version=0; bool visible=false,actionable=false;
    uint8_t pixels[CANDIDATE_STRIP_BYTES];
    assert(candidate_snapshot(&version,&action_version,&visible,&actionable,pixels) && visible && actionable);
    assert(!memcmp(pixels,raster.bytes,raster.length));
    flick_set_candidate_handler(candidate_action);
    flick_set_candidate_frame(action_version,true);
    touch_event_t e={.kind=TOUCH_DOWN,.x=UI_CANDIDATE_X+(2*slot+1)*UI_CANDIDATE_W/6,
                     .y=UI_CHOICES_Y+UI_CANDIDATE_H/4};
    flick_input(e,10000); e.kind=TOUCH_UP; flick_input(e,82000);
    assert(reportRoute==route && report[7]==0xa7 && candidate_u32(report)==token && report[4]==slot);
}

static uint32_t hintHash;
static unsigned hintLength;
static size_t strokeCount;
static uint8_t lastUsage;
static bool acceptKeys(const flick_key_t *keys,size_t count)
{
    if (!keys || !count) return false;
    strokeCount+=count;
    lastUsage=keys[count-1].usage;
    return true;
}
static void readingHint(uint32_t hash,unsigned length) { hintHash=hash; hintLength=length; }
static void key(unsigned cell,int dx,int dy)
{
    static int64_t when=5000;
    int x=(ui_col_edge(cell%5)+ui_col_edge(cell%5+1))/2;
    int y=UI_KEY_TOP+(cell/5)*UI_ROW_H+UI_ROW_H/2;
    flick_input((touch_event_t){.kind=TOUCH_DOWN,.x=x,.y=y},when);
    flick_input((touch_event_t){.kind=TOUCH_UP,.x=x+dx,.y=y+dy},when+60000);
    when+=110000;
}

int main(int argc,char **argv)
{
    @autoreleasepool {
        assert(argc==5);
        NSString *kind=@(argv[4]);
        BOOL literal=[kind containsString:@"literal"];
        BOOL began=[kind containsString:@"began"],end=[kind containsString:@"end"];
        NSString *prefix=end ? @"" : @"まえ", *tail=end ? @"" : @"うしろ";
        NSString *reading=literal ? @"こんにちわ" : began ? @"はじめた" : @"きょう", *word=literal ? reading : began ? @"始めた" : @"今日";
        NSString *original=[@[prefix,reading,tail] componentsJoinedByString:@""];
        NSString *expected=[@[prefix,word,tail] componentsJoinedByString:@""];
        pid_t pid=atoi(argv[1]);
        NSString *folder=@(argv[2]);
        id app=CFBridgingRelease(AXUIElementCreateApplication(pid));
        id field=findEditor(app,16);
        assert(field);
        FlickTypingChoices *typing=[[FlickTypingChoices alloc] initWithDictionary:@"host/macos/prediction-data/words.sqlite3"];
        NSDictionary *before=readEditor(field);
        assert(([before[@"text"] isEqual:[@[prefix,[reading substringToIndex:literal ? 0 : 1],tail] componentsJoinedByString:@""]]));
        [typing choicesForEditor:before];
        assert([NSData.data writeToFile:[folder stringByAppendingPathComponent:@"compose"] atomically:YES]);
        __block NSDictionary *edit;
        assert(waitForEdit(^BOOL {
            edit=readEditor(field);
            return [edit[@"text"] isEqual:original] && [edit[@"caret"] unsignedIntegerValue]==prefix.length+reading.length;
        }));
        flick_init(acceptKeys,NULL);
        flick_set_reading_handler(readingHint);
        if (literal) { key(2,0,48); key(17,0,-48); key(7,-48,0); key(6,-48,0); key(17,0,0); }
        else if (began) { key(8,0,0); key(3,-48,0); key(16,0,0); key(11,48,0); key(6,0,0); }
        else { key(2,-48,0); key(12,0,48); key(16,0,0); key(1,0,-48); }
        assert(hintLength==reading.length && hintHash==flick_reading_hash(reading.UTF8String));
        [typing observeReadingHash:hintHash length:hintLength field:field];
        NSArray *rows=[typing choicesForEditor:edit];
        if ([kind containsString:@"rich"]) {
            // Native IME rows can use a different order than the local dictionary.
            NSArray *native=@[@{@"text":word},@{@"text":reading}];
            NSArray *visible=FlickRowsForComposition(native,rows,edit);
            rows=FlickCommitTargets(visible,rows);
        }
        NSUInteger slot=[[rows valueForKey:@"text"] indexOfObject:word];
        assert(slot<3 && [rows[slot][@"reading"] isEqual:reading]);
        assert(NSEqualRanges([rows[slot][@"span"] rangeValue],NSMakeRange(prefix.length,reading.length)));
        uint32_t token=39117;
        hid_route_t route=atoi(argv[3]) ? HID_ROUTE_BLE : HID_ROUTE_USB;
        tapSlot(FlickEditorRaster(edit,rows),route,token,(unsigned)slot);
        // The test editor stays in the background. Bind to its known PID and field.
        BOOL (^current)(void)=^BOOL { return fieldBelongsTo(field,pid) && plainEditor(field); };
        assert(!FlickCommitTypingSlot(rows,token+1,candidate_u32(report),report[4],field,current));
        assert(!FlickCommitTypingSlot(rows,token,candidate_u32(report),report[4],field,^BOOL {return NO;}));
        assert([NSData.data writeToFile:[folder stringByAppendingPathComponent:@"commit"] atomically:YES]);
        assert(waitForEdit(^BOOL { return [NSFileManager.defaultManager fileExistsAtPath:[folder stringByAppendingPathComponent:@"committed"]]; }));
        NSDictionary *target=rows[report[4]];
        assert(replaceCommittedReading(field,[target[@"span"] rangeValue],reading,word,current));
        if (!literal) assert(!FlickCommitTypingSlot(rows,token,candidate_u32(report),report[4],field,current));
        NSDictionary *after=readEditor(field);
        assert([after[@"text"] isEqual:expected] && [after[@"caret"] unsignedIntegerValue]==prefix.length+word.length);
        assert(!after[@"marked"] && !after[@"selected"]);
        if (literal) {
            size_t previous=strokeCount;
            key(18,0,0);
            assert(strokeCount==previous+1 && lastUsage==0x36);
        }
        puts("PASS reading > raster > firmware DOWN/UP > action report > selected word in editor");
    }
}
