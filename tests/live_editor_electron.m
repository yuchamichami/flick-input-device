// Explicit foreground test, run with a standalone Electron binary from the project root.
#import <AppKit/AppKit.h>
#import "../host/macos/editor_context.h"
#import <unistd.h>

int main(int argc,const char **argv) {
    @autoreleasepool {
        if(argc!=3)return 1;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        NSRunningApplication *prior=NSWorkspace.sharedWorkspace.frontmostApplication;
        NSTask *task=[NSTask new];
        task.executableURL=[NSURL fileURLWithPath:@(argv[1])];
        task.arguments=@[@"tests/live_editor_electron.js",@(argv[2])];
        NSPipe *signal=[NSPipe pipe];
        task.standardOutput=signal;
        if(![task launchAndReturnError:nil])return 2;
        pid_t pid=task.processIdentifier;
        @try {
            if(![signal.fileHandleForReading readDataOfLength:6].length)return 3;
            NSRunningApplication *app=[NSRunningApplication runningApplicationWithProcessIdentifier:pid];
            if(![app.bundleIdentifier isEqual:@"com.github.Electron"])return 4;
            [app activateWithOptions:0];
            id field=nil;
            for(int i=0;i<50 && !field;i++) { usleep(30000);field=FlickFocusedInsertionField(pid); }
            [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.25]];
            if(!field || !app.active)return 5;
            NSDictionary *ctx=nil;
            for(int i=0;i<12 && !ctx;i++){
                ctx=FlickLocalDisplayContext();
                if(!ctx)[NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.025]];
            }
            if(![ctx[@"field"] isEqual:field] || ![ctx[@"text"] isEqual:@"F0"] || [ctx[@"caret"] intValue]!=2)return 6;
            FlickDraftSpan *span=[FlickDraftSpan atCaret:field matchingContext:ctx];
            if(!span)return 7;
            NSArray *sequence=@[@"か",@"かな",@"か",@"が",@"がっこう",@"学校",@"学校です",
                                @"学校です\n",@"学校です\nかな",@"学校です\n仮名",@"学校です\n仮名。"];
            for(NSString *word in sequence){
                if(!app.active || !FlickEditorIsFocused(field))return 8;
                BOOL ok=[span preview:word];
                for(int i=0;!ok && i<14;i++){usleep(6000);ok=[span preview:word];}
                if(!ok)return 9;
            }
            if(![span replaceWith:sequence.lastObject])return 10;
            NSDictionary *final=FlickLocalDisplayContext();
            if(![final[@"field"] isEqual:field] || ![final[@"text"] isEqual:@"F0学校です\n仮名。"])return 11;
            puts("PASS: Electron rich text, live replacement, conversion and typing after a line break");
        } @finally {
            if(NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier==pid)[prior activateWithOptions:0];
            if(task.running)[task terminate];
        }
        return 0;
    }
}
