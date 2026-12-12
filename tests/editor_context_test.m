#import "../host/macos/editor_context.m"
#import <assert.h>

// Keep the native AppKit test editor invisible and in the background. Only its
// freshly spawned PID is queried, so the active user's document is never touched.
static void fixture(NSString *mode)
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    [NSApp finishLaunching];
    NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,320,96)
        styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    window.alphaValue = 0;
    if ([mode isEqual:@"secure"]) {
        NSSecureTextField *secure = [[NSSecureTextField alloc] initWithFrame:NSMakeRect(0,0,200,30)];
        [window.contentView addSubview:secure];
    } else if ([mode isEqual:@"search"]) {
        NSSearchField *search = [[NSSearchField alloc] initWithFrame:NSMakeRect(0,0,200,30)];
        search.stringValue=@"きょう";
        [window.contentView addSubview:search];
    } else {
        NSTextView *editor = [[NSTextView alloc] initWithFrame:NSMakeRect(0,0,320,96)];
        editor.string = @"前の文🙂。後の文";
        window.contentView=editor;
        [window makeFirstResponder:editor];
        NSUInteger offset = [@"前の文🙂。" length];
        [editor setSelectedRange:NSMakeRange(offset,0)];
        NSString *reading=[mode isEqual:@"literal"] ? @"こんにちわ" : @"きょう";
        [editor setMarkedText:reading selectedRange:NSMakeRange(reading.length,0) replacementRange:NSMakeRange(NSNotFound,0)];
        if ([mode isEqual:@"literal"] || [mode isEqual:@"settled"]) [editor insertText:reading replacementRange:editor.markedRange];
        if ([mode isEqual:@"committed"]) [editor insertText:@"今日" replacementRange:editor.markedRange];
    }
    [window orderBack:nil];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,150*NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        (void)window.contentView;
        puts("ready"); fflush(stdout);
    });
    [NSApp run];
}

static id testField(id element, unsigned depth)
{
    id role=axRead(element,@"AXRole");
    if ([role isEqual:@"AXTextArea"] || [role isEqual:@"AXTextField"]) return element;
    if (depth) for (id child in axRead(element,@"AXChildren")) {
        id match = testField(child,depth-1);
        if (match) return match;
    }
    return nil;
}

static BOOL inspect(NSString *binary, NSString *mode)
{
    NSTask *task = [NSTask new]; task.executableURL = [NSURL fileURLWithPath:binary];
    task.arguments = @[@"--fixture",mode];
    NSPipe *status = [NSPipe pipe]; task.standardOutput=status;
    [task launch];
    NSData *ready = status.fileHandleForReading.availableData;
    BOOL ok=NO;
    @try {
        if (!ready.length) return NO;
        id app=CFBridgingRelease(AXUIElementCreateApplication(task.processIdentifier));
        id field=nil;
        for (id window in axRead(app,@"AXWindows")) {
            field=testField(window,5);
            if (field) break;
        }
        if (!field) { fprintf(stderr,"fixture field unavailable\n"); return NO; }
        if ([mode isEqual:@"secure"]) return !plainEditor(field) && !FlickInsertLineBreak(field);
        if ([mode isEqual:@"search"]) return !FlickInsertLineBreak(field) && [axRead(field,@"AXValue") isEqual:@"きょう"];
        if (!plainEditor(field)) { fprintf(stderr,"fixture not classified as editor\n"); return NO; }
        NSDictionary *result=fieldSnapshot(field);
        BOOL literal=[mode isEqual:@"literal"];
        BOOL composing=[mode isEqual:@"marked"];
        NSString *word=literal ? @"こんにちわ" : (composing || [mode isEqual:@"settled"]) ? @"きょう" : @"今日";
        NSString *prefix=@"前の文🙂。";
        NSString *expected=[@[prefix,word,@"後の文"] componentsJoinedByString:@""];
        ok=[result[@"text"] isEqual:expected] && [result[@"caret"] unsignedIntegerValue]==prefix.length+word.length;
        if (composing) ok=ok && result[@"marked"] && NSEqualRanges([result[@"marked"] rangeValue],NSMakeRange(prefix.length,word.length));
        else ok=ok && !result[@"marked"];
        if (ok && literal) {
            ok=replaceCommittedReading(field,NSMakeRange(prefix.length,word.length),word,word,^BOOL {
                return fieldBelongsTo(field,task.processIdentifier);
            }) && !fieldSnapshot(field)[@"marked"] && [fieldSnapshot(field)[@"text"] isEqual:expected];
        } else if (ok && composing) {
            return !replaceCommittedReading(field,NSMakeRange(prefix.length,word.length),word,@"今日",^BOOL {return YES;});
        } else if (ok && [mode isEqual:@"settled"]) {
            NSRange source=NSMakeRange(prefix.length,word.length);
            ok=!replaceCommittedReading(field,source,@"きのう",@"昨日",^BOOL { return fieldBelongsTo(field,task.processIdentifier); }) &&
                replaceCommittedReading(field,source,word,@"今日",^BOOL { return fieldBelongsTo(field,task.processIdentifier); }) &&
                [fieldSnapshot(field)[@"text"] isEqual:[NSString stringWithFormat:@"%@今日後の文",prefix]];
            word=@"今日";
        }
        if (ok && literal) {
            ok=AXUIElementSetAttributeValue((__bridge AXUIElementRef)field,kAXSelectedTextAttribute,CFSTR("、"))==kAXErrorSuccess &&
               [fieldSnapshot(field)[@"text"] isEqual:[NSString stringWithFormat:@"%@%@、後の文",prefix,word]];
        } else if (ok) {
            NSString *after=[NSString stringWithFormat:@"%@%@\n後の文",prefix,word];
            ok=FlickInsertLineBreak(field) && [fieldSnapshot(field)[@"text"] isEqual:after];
        }
        if (!ok) fprintf(stderr,"fixture snapshot mismatch: kind=%s text_length=%lu caret=%lu marked=%d\n",
            mode.UTF8String,(unsigned long)[result[@"text"] length],(unsigned long)[result[@"caret"] unsignedIntegerValue],result[@"marked"]!=nil);
    } @finally {
        [task terminate]; [task waitUntilExit];
    }
    return ok;
}

static void testUnknownLength(void)
{
    NSString *doc=@"前の文🙂。きょう後の文";
    for (int strict=0; strict<=1; ++strict) for (NSUInteger caret=0; caret<=doc.length; ++caret) {
        if (caret && caret < doc.length && CFStringIsSurrogateLowCharacter([doc characterAtIndex:caret])) continue;
        NSUInteger count=NSNotFound, start=NSNotFound;
        __block unsigned calls=0;
        NSString *text=boundedText(caret,&count,&start,^NSString *(NSRange r, AXError *status) {
            assert(r.length<=80);
            ++calls;
            if (strict && NSMaxRange(r)>doc.length) { *status=kAXErrorIllegalArgument; return nil; }
            *status=kAXErrorSuccess;
            return [doc substringWithRange:NSMakeRange(r.location,MIN(r.length,doc.length-r.location))];
        });
        assert([text isEqual:doc] && count==doc.length && start==0 && calls<=(strict?7u:1u));
    }
    for (NSNumber *failure in @[@(kAXErrorCannotComplete),@(kAXErrorParameterizedAttributeUnsupported)]) {
        NSUInteger count=NSNotFound,start=NSNotFound;
        __block unsigned calls=0;
        assert(!boundedText(3,&count,&start,^NSString *(NSRange r, AXError *status) {
            (void)r; ++calls; *status=(AXError)failure.intValue; return nil;
        }) && calls==1);
    }
    puts("PASS: unknown document length, strict/clamping bounded providers and failure without retry");
}

static NSBundle *fixtureBundle(NSURL *directory, NSString *name, NSDictionary *metadata, NSString *artifact)
{
    NSFileManager *fm=NSFileManager.defaultManager;
    NSURL *app=[directory URLByAppendingPathComponent:[name stringByAppendingPathExtension:@"app"]];
    NSURL *contents=[app URLByAppendingPathComponent:@"Contents"];
    NSURL *file=[contents URLByAppendingPathComponent:artifact];
    assert([fm createDirectoryAtURL:file.URLByDeletingLastPathComponent withIntermediateDirectories:YES
                         attributes:nil error:NULL]);
    assert([[NSData data] writeToURL:file atomically:YES]);
    NSMutableDictionary *info=[@{@"CFBundleIdentifier":[@"test.flick." stringByAppendingString:name],
                                 @"CFBundlePackageType":@"APPL"} mutableCopy];
    [info addEntriesFromDictionary:metadata];
    assert([info writeToURL:[contents URLByAppendingPathComponent:@"Info.plist"] atomically:YES]);
    NSBundle *bundle=[NSBundle bundleWithURL:app];
    assert(bundle && bundle.bundleIdentifier);
    return bundle;
}

static void testElectronBundles(void)
{
    NSURL *project=[NSURL fileURLWithPath:@(__FILE__)].URLByDeletingLastPathComponent.URLByDeletingLastPathComponent;
    NSURL *directory=[[project URLByAppendingPathComponent:@"build/host-test"]
        URLByAppendingPathComponent:NSUUID.UUID.UUIDString];
    @try {
        // This matches the signed app's metadata shape even when the Electron framework has been renamed.
        NSDictionary *asar=@{@"ElectronAsarIntegrity":@{@"Resources/app.asar":@{@"algorithm":@"SHA256",
            @"hash":@"463dc668e2650299706a6820a28ab5e45c12cf93d65239c2fe8a7c07ad834b44"}}};
        assert(electronBundle(fixtureBundle(directory,@"branded",asar,@"Resources/app.asar")));
        assert(electronBundle(fixtureBundle(directory,@"stock",@{},
            @"Frameworks/Electron Framework.framework/Electron Framework")));
        assert(!electronBundle(fixtureBundle(directory,@"native",@{},@"Resources/app.asar")));
    } @finally {
        assert([NSFileManager.defaultManager removeItemAtURL:directory error:NULL]);
    }
    puts("PASS: branded Electron metadata, stock Electron framework, unrelated application");
}

// Set ELECTRON to a standalone test runtime to exercise Chromium's real AX offsets.
static void testParagraphBoundary(NSString *runtime)
{
    NSString *folder=[@"build/host-test" stringByAppendingPathComponent:NSUUID.UUID.UUIDString];
    assert([NSFileManager.defaultManager createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:NULL]);
    folder=[NSURL fileURLWithPath:folder].path;
    NSTask *app=[NSTask new];
    app.executableURL=[NSURL fileURLWithPath:runtime];
    app.arguments=@[[NSURL fileURLWithPath:@"tests/candidate_web_fixture.js"].path,folder,@"rich-newline"];
    [app launch];
    @try {
        id target=CFBridgingRelease(AXUIElementCreateApplication(app.processIdentifier));
        NSDate *deadline=[NSDate dateWithTimeIntervalSinceNow:5];
        do {
            if ([NSFileManager.defaultManager fileExistsAtPath:[folder stringByAppendingPathComponent:@"ready"]]) {
                id field=axRead(target,@"AXFocusedUIElement");
                if (!plainEditor(field)) {
                    for (id window in axRead(target,@"AXWindows")) {
                        field=testField(window,20);
                        if (plainEditor(field)) break;
                    }
                }
                NSDictionary *display=paragraphDisplay(field);
                if ([display[@"text"] isEqual:@"文章。\n"] && [display[@"caret"] unsignedIntegerValue]==4) {
                    puts("PASS: Electron paragraph boundary at end of document"); return;
                }
            }
            [NSThread sleepForTimeInterval:0.04];
        } while ([deadline timeIntervalSinceNow]>0);
        assert(!"missing trailing paragraph in Electron");
    } @finally {
        [app terminate]; [app waitUntilExit];
        [NSFileManager.defaultManager removeItemAtPath:folder error:NULL];
    }
}

int main(int argc,char **argv)
{
    @autoreleasepool {
        if (argc==3 && !strcmp(argv[1],"--fixture")) { fixture(@(argv[2])); return 0; }
        if (getenv("ELECTRON")) testParagraphBoundary(@(getenv("ELECTRON")));
        testElectronBundles();
        NSString *path=[NSURL fileURLWithPath:@(argv[0])].URLByStandardizingPath.path;
        for (NSString *mode in @[@"literal",@"marked",@"settled",@"committed",@"secure",@"search"])
            if (!inspect(path,mode)) return 1;
        puts("PASS: isolated background macOS text view, Japanese marked/committed text, UTF-16 caret and secure field");
        // A long selection can start outside the snippet. Its visible part,
        // marked range, and caret are relative to the trimmed grapheme slice.
        NSDictionary *r=snippet(@"AB🙂きょZ",100,200,NSMakeRange(80,26),NSMakeRange(104,2));
        assert([r[@"text"] isEqual:@"B🙂きょ"] && [r[@"caret"] unsignedIntegerValue]==5);
        assert(NSEqualRanges([r[@"selected"] rangeValue],NSMakeRange(0,5)));
        assert(NSEqualRanges([r[@"marked"] rangeValue],NSMakeRange(3,2)));
        puts("PASS: bounded UTF-16 selection/marked range and grapheme edges");
        testUnknownLength();
    }
}
