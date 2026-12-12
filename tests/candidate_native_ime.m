// Called only by the opt-in foreground Electron fixture. Send all events to its PID.
#define main candidate_application_main
#import "../host/macos/candidate_mirror.m"
#undef main
#import <assert.h>
#import <unistd.h>

static void typeKeys(pid_t pid, NSArray<NSNumber *> *keys)
{
    for (NSNumber *key in keys) {
        assert(NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier==pid);
        assert(FlickPostEditorKey(pid,key.unsignedShortValue));
        usleep(26000);
    }
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc!=5) return 2;
        [NSApplication sharedApplication];
        pid_t pid=atoi(argv[1]);
        NSString *reading=@(argv[2]), *word=@(argv[3]);
        NSRunningApplication *fixture=[NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        if (![fixture.bundleIdentifier isEqual:@"com.github.Electron"] ||
            NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier!=pid) return 3;
        NSDictionary *keys=@{@"こんにちわ":@[@40,@31,@45,@45,@45,@34,@8,@4,@34,@13,@0],
                             @"これ":@[@40,@31,@15,@14],
                             @"とく":@[@17,@31,@40,@32], @"とくに":@[@17,@31,@40,@32,@45,@34],
                             @"きょう":@[@40,@34,@16,@31,@51,@7,@16,@31,@32],
                             @"はじめた":@[@4,@0,@1,@4,@34,@51,@38,@34,@46,@14,@17,@0]};
        if (!keys[reading]) return 4;
        TISInputSourceRef old=TISCopyCurrentKeyboardInputSource();
        NSArray *sources=CFBridgingRelease(TISCreateInputSourceList((__bridge CFDictionaryRef)
            @{(__bridge id)kTISPropertyInputSourceID:@"com.apple.inputmethod.Kotoeri.RomajiTyping.Japanese"},false));
        if (!old || !sources.count) return 5;
        @try {
            if (TISSelectInputSource((__bridge TISInputSourceRef)sources[0])!=noErr) return 6;
            for (unsigned i=0;i<40 && !appleJapaneseSelected();++i) usleep(25000);
            if (!appleJapaneseSelected()) return 9;
            usleep(250000);
            // AX focus becomes available asynchronously in a freshly opened editor.
            for (unsigned i=0;i<60 && !FlickEditorContextForCandidatePanel(YES)[@"field"];++i) usleep(20000);
            if ([reading isEqual:@"これ"]) typeKeys(pid,@[@34,@34,@45,@14,@43]); // Still composing いいね、
            typeKeys(pid,keys[reading]);
            usleep(240000);
            CandidateApp *app=[CandidateApp new];
            app.reader=[CandidateReader new];
            app.reader.system=CFBridgingRelease(AXUIElementCreateSystemWide());
            app.typing=[[FlickTypingChoices alloc] initWithDictionary:@"host/macos/prediction-data/words.sqlite3"];
            app.linked=YES; app.nextLinkCheck=DBL_MAX;
            NSDictionary *editor=nil;
            for (unsigned i=0;i<60;++i) {
                editor=FlickEditorContextForCandidatePanel(YES);
                if (editor[@"field"] && [editor[@"text"] containsString:reading]) break;
                usleep(20000);
            }
            [app.typing observeReadingHash:flick_reading_hash(reading.UTF8String) length:reading.length field:editor[@"field"]];
            [app poll:nil];
            NSUInteger slot=[[app.displayed valueForKey:@"text"] indexOfObject:word];
            for (unsigned page=0;slot>=Slots && page<4 && app.displayed.firstObject[@"reading"];++page) {
                [app handleAction:CANDIDATE_NEXT token:app.token];
                slot=[[app.displayed valueForKey:@"text"] indexOfObject:word];
            }
            if (slot>=Slots || !app.token || !editor[@"field"]) {
                fprintf(stderr,"fixture candidate unavailable, focus=%d editor=%d reading=%d rows=%lu japanese=%d\n",
                        NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier==pid,editor!=nil,
                        [editor[@"text"] containsString:reading],(unsigned long)app.displayed.count,appleJapaneseSelected());
                return 7;
            }
            uint32_t token=app.token;
            [app handleAction:(unsigned)slot token:token];
            [app handleAction:(unsigned)slot token:token]; // replay the same delivered selection
            [NSData.data writeToFile:[@(argv[4]) stringByAppendingPathComponent:@"picked"] atomically:YES];
            for (unsigned i=0;i<1000;i++) {
                if ([NSFileManager.defaultManager fileExistsAtPath:[@(argv[4]) stringByAppendingPathComponent:@"comma"]]) {
                    if ([reading isEqual:@"これ"]) typeKeys(pid,@[@2,@14]); // Continue with で after choosing コレ.
                    typeKeys(pid,@[@43]); return 0;
                }
                usleep(5000);
            }
            return 8;
        } @finally {
            usleep(120000); TISSelectInputSource(old); CFRelease(old);
        }
    }
}
