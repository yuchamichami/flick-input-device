#import "../host/macos/typing_choices.h"
#import <assert.h>
#import "../main/candidate_wire.h"
static NSDictionary *edit(NSString *text,NSUInteger caret) {
    return @{@"text":text,@"caret":@(caret),@"offset":@0,@"field":@1};
}
int main(void) { @autoreleasepool {
    FlickTypingChoices *p=[[FlickTypingChoices alloc] initWithDictionary:@"host/macos/prediction-data/words.sqlite3"];
    assert(p);
    for (NSString *step in @[@"前", @"前k", @"前き", @"前きx", @"前きょ", @"前きょう"]) {
        [p choicesForEditor:edit(step,step.length)];
    }
    NSDictionary *e=edit(@"前きょう",4);
    NSArray *page=[p choicesForEditor:e];
    assert([page[1][@"text"] isEqual:@"今日"] && NSEqualRanges([page[1][@"span"] rangeValue],NSMakeRange(1,3)));
    [p movePage:1]; assert(![[p choicesForEditor:e] isEqual:page]);
    assert(![p choicesForEditor:edit(@"前きょう",2)].count);
    assert(![p choicesForEditor:nil].count);
    assert(![p choicesForEditor:e].count);
    for(NSString *r in @[@"あした",@"でんわ",@"へんかん"]) {
        NSMutableDictionary *m=[edit(r,r.length) mutableCopy]; m[@"marked"]=[NSValue valueWithRange:NSMakeRange(0,r.length)];
        assert([p choicesForEditor:m].count>=2);
    }
    [p choicesForEditor:nil];
    [p choicesForEditor:edit(@"長い文",3)];
    NSDictionary *scrolled=@{@"text":@"い文き", @"offset":@1, @"caret":@3, @"field":@1};
    [p choicesForEditor:scrolled];
    scrolled=@{@"text":@"文きょう", @"offset":@2, @"caret":@4, @"field":@1};
    assert([[[p choicesForEditor:scrolled] valueForKey:@"text"] containsObject:@"今日"]);
    [p choicesForEditor:nil];
    for (NSString *step in @[@"ね",@"ねき",@"ねきよ",@"ねき",@"ねきxy"]) {
        [p choicesForEditor:edit(step,step.length)];
    }
    for (NSString *step in @[@"ねきょ",@"ねきょう"]) {
        NSMutableDictionary *part=[edit(step,step.length) mutableCopy];
        part[@"marked"]=[NSValue valueWithRange:NSMakeRange(2,step.length-2)];
        NSArray *rows=[p choicesForEditor:part];
        assert([rows.firstObject[@"reading"] isEqual:[step substringFromIndex:1]]);
        NSArray *suffix=@[@{@"text":@"ょう"}];
        assert([FlickRowsForComposition(suffix,rows,part) isEqual:rows]);
        assert([FlickRowsForComposition(suffix,rows,edit(step,step.length)) isEqual:rows]);
        assert(NSEqualRanges([rows.firstObject[@"span"] rangeValue],NSMakeRange(1,step.length-1)));
        if ([step hasSuffix:@"う"]) assert([[rows valueForKey:@"text"] containsObject:@"今日"]);
    }
    [p choicesForEditor:nil];
    [p choicesForEditor:edit(@"き",1)];
    [p finish];
    NSMutableDictionary *part=[edit(@"きょ",2) mutableCopy];
    part[@"marked"]=[NSValue valueWithRange:NSMakeRange(1,1)];
    assert([[[p choicesForEditor:part] firstObject][@"reading"] isEqual:@"ょ"]);
    // A switch into kana mode can deliver the first snapshot after the first key.
    [p choicesForEditor:nil];
    [p choicesForEditor:edit(@"は",1)];
    for (NSString *step in @[@"はし", @"は", @"はじ", @"はじめ", @"はじめた"]) {
        [p observeReadingHash:flick_reading_hash(step.UTF8String) length:(unsigned)step.length field:@1];
        [p choicesForEditor:edit(step,step.length)];
    }
    NSArray *began=[p choicesForEditor:edit(@"はじめた",4)];
    assert([began.firstObject[@"reading"] isEqual:@"はじめた"]);
    assert([[began valueForKey:@"text"] containsObject:@"始めた"]);
    [p choicesForEditor:nil];
    [p choicesForEditor:edit(@"既存のかな",5)];
    [p choicesForEditor:edit(@"既存のかなは",6)];
    NSMutableDictionary *narrow=[edit(@"既存のかなはじ",7) mutableCopy];
    narrow[@"marked"]=[NSValue valueWithRange:NSMakeRange(6,1)];
    assert([[[p choicesForEditor:narrow] firstObject][@"reading"] isEqual:@"はじ"]);
    puts("PASS local candidates, unmarked edits, marked text, paging, caret and focus barriers");
} }
