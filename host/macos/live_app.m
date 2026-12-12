#import "live_input.m"

@interface LiveApp : NSObject <NSApplicationDelegate>
@end
@implementation LiveApp {
    NSStatusItem *_item;
    NSMenuItem *_status,*_settings;
    LiveReceiver *_receiver;
    FlickMemo *_memo;
    BOOL _trusted, _running;
    double _nextCheck, _nextProbe;
    id _activity;
}
- (void)show:(NSString *)msg
{
    if ([_status.title isEqual:msg]) return;
    _status.title=msg;
    _item.button.toolTip=msg;
    _item.button.image=[NSImage imageWithSystemSymbolName:_trusted ? @"character.bubble" : @"exclamationmark.triangle"
                                accessibilityDescription:msg];
    if (getenv("FLICK_CANDIDATE_DIAG")) fprintf(stderr,"receiver-state %s\n",msg.UTF8String);
}
- (void)openMemo:(id)sender
{
    (void)sender;
    if (!_memo) _memo=[FlickMemo new];
    [_memo open];
    _nextCheck=0;
}
- (void)openSettings:(id)sender
{
    (void)sender;
    AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)@{(__bridge NSString *)kAXTrustedCheckOptionPrompt:@YES});
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"]];
}
- (void)rescan:(id)sender
{
    (void)sender;_nextCheck=0;
    dispatch_async(_receiver.queue,^{ candidate_hid_disconnect(); });
}
- (BOOL)applicationShouldHandleReopen:(NSApplication *)application hasVisibleWindows:(BOOL)visible
{
    (void)application;(void)visible;
    if (!_trusted || _memo) [self openMemo:nil]; else [self rescan:nil];
    return NO;
}
- (void)poll:(NSTimer *)timer
{
    (void)timer;
    if (stopping) { [NSApp terminate:nil]; return; }
    double now=uptime();
    if (now>=_nextCheck) {
        _trusted=AXIsProcessTrusted(); _settings.hidden=_trusted;
        _nextCheck=now+0.5;
    }
    BOOL memo=_memo.focused;
    if (!_trusted && !memo) {
        if (_running) { [_receiver close]; _running=NO; }
        [self show:@"アクセシビリティの許可が必要です"];return;
    }
    if (!_running) { [_receiver start];_running=YES; }
    flick_connection_t route=candidate_hid_connection();
    BOOL secure=IsSecureEventInputEnabled();
    NSRunningApplication *front=NSWorkspace.sharedWorkspace.frontmostApplication;
    pid_t pid=front.processIdentifier;
    device_hid_browser_active([front.bundleIdentifier isEqual:@"com.google.Chrome"] ||
                              [front.bundleIdentifier isEqual:@"com.microsoft.edgemac"] ||
                              [front.bundleIdentifier isEqual:@"org.chromium.Chromium"]);
    id target=nil;
    if (!secure && route!=FLICK_WAITING) {
        if (memo) target=_memo;
        else if (pid!=getpid() && _trusted) {
            target=FlickFocusedInsertionField(pid);
            if (!target && uptime()>=_nextProbe) {
                _nextProbe=uptime()+0.25;
                target=FlickLocalDisplayContext()[@"field"];
            }
            if (pid!=NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier) target=nil;
        }
    }
    [_receiver focus:target owner:secure ? 0 : pid];
    if (target && !_activity)
        _activity=[NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep reason:@"Flick Kana から入力中"];
    else if (!target && _activity) { [NSProcessInfo.processInfo endActivity:_activity];_activity=nil; }
    if (secure) { [self show:@"保護された入力のため停止中"];return; }
    if (route==FLICK_WAITING) {
        [self show:candidate_hid_open_failed() ? @"USB接続を確認してください" : @"端末のキー画面を開いてください"];return;
    }
    NSString *state=!target ? @"入力欄を選択してください" : _receiver.failed ? @"入力位置を確認中" :
        _receiver.field.base ? @"本文表示・入力 OK" : @"入力のみ";
    [self show:[NSString stringWithFormat:@"%@　%@",route==FLICK_USB ? @"USB" : @"BLE",state]];
}
- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;
    _receiver=[LiveReceiver new];
    _item=[NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    NSMenu *menu=[NSMenu new];
    _status=[menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    [menu addItemWithTitle:@"Flick メモを開く" action:@selector(openMemo:) keyEquivalent:@""].target=self;
    _settings=[menu addItemWithTitle:@"アクセシビリティ設定を開く…" action:@selector(openSettings:) keyEquivalent:@""];
    _settings.target=self;
    [menu addItemWithTitle:@"端末を再接続" action:@selector(rescan:) keyEquivalent:@""].target=self;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:@"終了" action:@selector(terminate:) keyEquivalent:@""].target=NSApp;
    _item.menu=menu;
    [NSWorkspace.sharedWorkspace.notificationCenter addObserver:self selector:@selector(rescan:) name:NSWorkspaceDidWakeNotification object:nil];
    if ([NSProcessInfo.processInfo.arguments containsObject:@"--memo"]) [self openMemo:nil];
    [self poll:nil];
    [NSRunLoop.mainRunLoop addTimer:[NSTimer timerWithTimeInterval:0.04 target:self selector:@selector(poll:) userInfo:nil repeats:YES] forMode:NSRunLoopCommonModes];
}
- (void)applicationWillTerminate:(NSNotification *)note
{
    (void)note; [_receiver close];
    if (_activity) [NSProcessInfo.processInfo endActivity:_activity];
}
@end

int main(int argc,const char **argv)
{
    @autoreleasepool {
        if (argc==2 && !strcmp(argv[1],"--self-test")) {
            NSData *page=FlickInlineEditorPage(@{@"text":@"学校です",@"caret":@4},12,0);
            if (page.length!=CANDIDATE_STRIP_BYTES) return 1;
            puts("Local text receiver OK");return 0;
        }
        if (argc==2 && !strcmp(argv[1],"--probe")) return AXIsProcessTrusted()?0:1;
        if (argc!=1 && (argc!=2 || strcmp(argv[1],"--memo"))) return 2;
        signal(SIGINT,stop);signal(SIGTERM,stop);
        [NSApplication sharedApplication];[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        __attribute__((objc_precise_lifetime)) LiveApp *app=[LiveApp new];
        NSApp.delegate=app;[NSApp run];return 0;
    }
}
