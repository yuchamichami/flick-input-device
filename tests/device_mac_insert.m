// Explicit foreground fixture: every insertion is restricted to our child process.
#import <AppKit/AppKit.h>
#import "../host/macos/editor_context.h"
#import <unistd.h>

static void editor(void)
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp finishLaunching];
    NSWindow *window=[[NSWindow alloc] initWithContentRect:NSMakeRect(180,180,360,110)
        styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:NO];
    window.title=@"Flick 入力テスト";
    NSTextView *view=[[NSTextView alloc] initWithFrame:window.contentView.bounds];
    window.contentView=view;
    view.string=@"前🙂後";
    [view setSelectedRange:NSMakeRange([@"前🙂" length],0)];
    [window makeFirstResponder:view];
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    [NSApp run];
}

int main(int argc,const char **argv)
{
    @autoreleasepool {
        if(argc==2 && !strcmp(argv[1],"--editor")) {editor(); return 0;}
        [NSApplication sharedApplication];
        NSRunningApplication *original=NSWorkspace.sharedWorkspace.frontmostApplication;
        if (argc==3 && !strcmp(argv[1],"--web-fixture")) {
            NSRunningApplication *app=[NSRunningApplication runningApplicationWithProcessIdentifier:atoi(argv[2])];
            if (![app.bundleIdentifier isEqual:@"com.github.Electron"]) return 8;
            [app activateWithOptions:0];
            @try {
                id field=nil;
                for (int i=0;i<80 && !(field=FlickFocusedInsertionField(app.processIdentifier));i++) usleep(50000);
                FlickDraftSpan *span=[FlickDraftSpan atCaret:field matchingContext:FlickLocalDisplayContext()];
                if (!span) return 9;
                for (NSString *word in @[@"が", @"がっこう", @"学校", @"学校です", @"学校です"]) {
                    if (![span replaceWith:word]) return 10;
                }
                return 0;
            } @finally {
                if (app.active) [original activateWithOptions:0];
            }
        }
        NSTask *child=[NSTask new];
        child.executableURL=[NSURL fileURLWithPath:@(argv[0])];
        child.arguments=@[@"--editor"];
        if(![child launchAndReturnError:nil]) return 2;
        @try {
            pid_t pid=child.processIdentifier;
            id field=nil;
            for(int i=0;i<80 && !(field=FlickFocusedInsertionField(pid));i++) usleep(50000);
            if(!field) return 3;
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.22]];
            for(NSString *word in @[@"いいね、コレ",@"学校",@"、"]) {
                if(!FlickEditorIsFocused(field) ||
                   !FlickInsertDeviceText(field,word)) {
                    fprintf(stderr,"Fixture insert failed for target %d, front %d, focused %d\n",pid, NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier,FlickEditorIsFocused(field));
                    return 4;
                }
            }
            FlickDraftSpan *draft=[FlickDraftSpan atCaret:field matchingContext:FlickLocalDisplayContext()];
            for (NSString *word in @[@"が", @"がっこう", @"学校", @"学校です", @"学校です", @""])
                if (![draft replaceWith:word]) return 6;
            if (![draft replaceWith:@"学"] || !FlickInsertDeviceText(field,@"外") ||
                [draft replaceWith:@"学校"]) return 7;
            NSDictionary *context=FlickEditorContextForCandidatePanel(NO);
            if(![context[@"text"] isEqual:@"前🙂いいね、コレ学校、学外後"]) return 5;
            puts("PASS: native macOS commit, live replacements, unchanged final, erase and external edit isolation");
            return 0;
        } @finally {
            BOOL restore=NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier==child.processIdentifier;
            [child terminate];
            if(restore) [original activateWithOptions:0];
        }
    }
}
