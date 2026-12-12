#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>
#import "editor_context.h"
#import "typing_choices.h"
#import "editor_raster.h"
#import "flick_memo.h"
#include <signal.h>
#include "candidate_hid.h"

enum { Width = CANDIDATE_STRIP_WIDTH, Height = CANDIDATE_STRIP_HEIGHT, Stride = Width / 8, Slots = 3 };
static volatile sig_atomic_t stopping;
static void stop(int signal) { (void)signal; stopping = 1; }

static id attribute(id element, NSString *key)
{
    if (!element) return nil;
    CFTypeRef value = NULL;
    AXError err = AXUIElementCopyAttributeValue((__bridge AXUIElementRef)element,
                                                (__bridge CFStringRef)key, &value);
    return err == kAXErrorSuccess ? CFBridgingRelease(value) : nil;
}

static CGRect frame(id element)
{
    id pos = attribute(element, @"AXPosition"), size = attribute(element, @"AXSize");
    CGRect r = CGRectZero;
    if (!pos || !size || CFGetTypeID((__bridge CFTypeRef)pos) != AXValueGetTypeID() ||
        CFGetTypeID((__bridge CFTypeRef)size) != AXValueGetTypeID() ||
        !AXValueGetValue((__bridge AXValueRef)pos, kAXValueCGPointType, &r.origin) ||
        !AXValueGetValue((__bridge AXValueRef)size, kAXValueCGSizeType, &r.size))
        return CGRectNull;
    return r;
}

static BOOL appleJapaneseSelected(void)
{
    TISInputSourceRef input = TISCopyCurrentKeyboardInputSource();
    if (!input) return NO;
    NSString *provider = (__bridge NSString *)TISGetInputSourceProperty(input, kTISPropertyBundleID);
    NSString *mode = (__bridge NSString *)TISGetInputSourceProperty(input, kTISPropertyInputModeID);
    BOOL yes = ([provider hasPrefix:@"com.apple.inputmethod.Kotoeri"] ||
                [provider hasPrefix:@"com.apple.JapaneseIM."]) && [mode hasPrefix:@"com.apple.inputmethod.Japanese"];
    CFRelease(input);
    return yes;
}

static id listInPanel(id el, unsigned depth)
{
    NSString *role = attribute(el, @"AXRole");
    if ([role isEqual:@"AXList"] && [attribute(el, @"AXIdentifier") isEqual:@"InputMethodCandidateList"])
        return el;
    if (!depth || !([role isEqual:@"AXWindow"] || [role isEqual:@"AXScrollArea"] ||
                    [role isEqual:@"AXGroup"] || [role isEqual:@"AXSplitGroup"])) return nil;
    NSArray *children = attribute(el, @"AXChildren");
    if (children.count > 24) return nil;
    for (id child in children) {
        id list = listInPanel(child, depth-1);
        if (list) return list;
    }
    return nil;
}

static void traceAction(const char *state)
{
    if (getenv("FLICK_CANDIDATE_DIAG")) {
        fprintf(stderr,"candidate-action %s\n",state);
        fflush(stderr);
    }
}

@interface CandidatePick : NSObject
@property(nonatomic,strong) id list, host, field, window, awaitingRow;
@property(nonatomic,copy) NSDictionary *row;
@property(nonatomic) CGWindowID panel, document;
@property(nonatomic) pid_t owner;
@property(nonatomic) NSTimeInterval deadline;
@property(nonatomic,copy) void (^onFinish)(void);
@property(nonatomic) BOOL pressed, pressSucceeded, triedDirect;
@property(nonatomic) NSUInteger expectedIndex, moves;
@end
@implementation CandidatePick
@end

@interface CandidateReader : NSObject
@property(nonatomic,strong) id system, list;
@property(nonatomic,strong) CandidatePick *pick;
@property(nonatomic) CGWindowID window;
@property(nonatomic) pid_t owner;
@property(nonatomic) NSUInteger first, total, anchorIndex;
@property(nonatomic,strong) id anchor;
@property(nonatomic,copy) NSString *anchorText;
- (BOOL)perform:(unsigned)action expected:(NSArray *)rows;
- (NSArray<NSDictionary *> *)readRows;
@end

@implementation CandidateReader

- (id)identify:(CGRect)bounds owner:(pid_t)pid
{
    // A CG panel and its AX window must match before examining its children.
    // A help/definition popup may share both owner and layer with the IME.
    id host = CFBridgingRelease(AXUIElementCreateApplication(pid));
    for (id win in attribute(host, @"AXWindows")) {
        CGRect ax = frame(win);
        if (CGRectIsNull(ax) || fabs(ax.origin.x - bounds.origin.x) > 3 ||
            fabs(ax.origin.y - bounds.origin.y) > 3 || fabs(ax.size.width - bounds.size.width) > 3 ||
            fabs(ax.size.height - bounds.size.height) > 3) continue;
        id list = listInPanel(win, 4);
        if (list) return list;
    }
    // Some typing apps expose the remote panel only through positional AX.
    CGFloat x = CGRectGetMinX(bounds) + MIN((CGFloat)30, bounds.size.width / 2);
    CGFloat y = CGRectGetMinY(bounds) + MIN((CGFloat)50, bounds.size.height / 2);
    AXUIElementRef raw = NULL;
    if (AXUIElementCopyElementAtPosition((__bridge AXUIElementRef)self.system, x, y, &raw)
        != kAXErrorSuccess) return nil;
    id hit = CFBridgingRelease(raw);
    pid_t owner = 0;
    if (AXUIElementGetPid((__bridge AXUIElementRef)hit, &owner) != kAXErrorSuccess || owner != pid) return nil;
    id win = [attribute(hit, @"AXRole") isEqual:@"AXWindow"] ? hit : attribute(hit, @"AXWindow");
    if (!win) return nil;
    CGRect ax = frame(win);
    if (CGRectIsNull(ax) || fabs(ax.origin.x - bounds.origin.x) > 3 ||
        fabs(ax.origin.y - bounds.origin.y) > 3 || fabs(ax.size.width - bounds.size.width) > 3 ||
        fabs(ax.size.height - bounds.size.height) > 3) return nil;
    return listInPanel(win, 4);
}

static NSString *candidateText(id row)
{
    // Apple's AXTitle is the exact surface form, including legitimate numeric
    // text such as "11/20". AXValueDescription is a spoken reading; ignore it.
    for (NSString *key in @[@"AXTitle", @"AXDescription"]) {
        id value = attribute(row, key);
        if ([value isKindOfClass:NSAttributedString.class]) value = [value string];
        if ([value isKindOfClass:NSString.class] && [value length] && [value length] <= 256) return value;
    }
    return nil;
}

static NSArray *axChildren(id list, NSUInteger start, NSUInteger count)
{
    CFArrayRef value = NULL;
    if (AXUIElementCopyAttributeValues((__bridge AXUIElementRef)list, kAXChildrenAttribute,
        (CFIndex)start, (CFIndex)count, &value) != kAXErrorSuccess) return @[];
    return CFBridgingRelease(value);
}

- (NSArray<NSDictionary *> *)page:(id)list
{
    CFIndex total = 0;
    if (AXUIElementGetAttributeValueCount((__bridge AXUIElementRef)list, kAXChildrenAttribute,
                                          &total) != kAXErrorSuccess || total <= 0) return @[];
    id selected = [attribute(list, @"AXSelectedChildren") firstObject];
    NSString *label = selected ? candidateText(selected) : @"";
    BOOL same = (!selected && !self.anchor) || [selected isEqual:self.anchor];
    if (self.total != (NSUInteger)total || !same || ![label isEqual:self.anchorText]) {
        NSArray *vis = attribute(list, @"AXVisibleChildren");
        id firstVisible = vis.firstObject;
        NSUInteger selIndex = NSNotFound, visIndex = NSNotFound;
        // Enumerate only row references (not candidate strings) to find the
        // native viewport; then read at most three titles per refresh.
        for (NSUInteger at=0; at<(NSUInteger)total; at+=128) {
            NSArray *refs = axChildren(list, at, MIN(128u, (NSUInteger)total-at));
            if (!refs.count) break;
            NSUInteger s = selected ? [refs indexOfObject:selected] : NSNotFound;
            NSUInteger v = firstVisible ? [refs indexOfObject:firstVisible] : NSNotFound;
            if (s != NSNotFound) selIndex = at+s;
            if (v != NSNotFound) visIndex = at+v;
            if ((selIndex != NSNotFound || !selected) && (visIndex != NSNotFound || !firstVisible)) break;
        }
        self.first = visIndex == NSNotFound ? 0 : visIndex;
        if (selIndex != NSNotFound && (selIndex < self.first || selIndex >= self.first+Slots))
            self.first = selIndex >= Slots-1 ? selIndex-(Slots-1) : 0;
        self.anchorIndex = selIndex;
        self.total = (NSUInteger)total;
        self.anchor = selected;
        self.anchorText = label ?: @"";
    }
    NSArray *items = axChildren(list, self.first, MIN((NSUInteger)Slots, self.total-self.first));
    NSMutableArray *out = [NSMutableArray array];
    for (id row in items) {
        if (![attribute(row, @"AXRole") isEqual:@"AXButton"]) return @[];
        NSString *word = candidateText(row);
        if (!word.length) return @[];
        [out addObject:@{@"text":word, @"selected":@([selected isEqual:row]), @"element":row,
                         @"window":@(self.window), @"pid":@(self.owner), @"index":@(self.first+out.count)}];
    }
    return out;
}

- (NSArray<NSDictionary *> *)readRows
{
    if (!IsSecureEventInputEnabled() && appleJapaneseSelected()) {
        pid_t front = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
        NSArray *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly |
                                          kCGWindowListExcludeDesktopElements, kCGNullWindowID));
        for (NSDictionary *item in windows) {
            if ([item[(__bridge id)kCGWindowOwnerPID] intValue] != front ||
                [item[(__bridge id)kCGWindowLayer] intValue] != 20) continue;
            CGRect r;
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)item[(__bridge id)kCGWindowBounds], &r) ||
                r.size.width < 45 || r.size.width > 720 || r.size.height < 16 || r.size.height > 900) continue;
            CGWindowID window = [item[(__bridge id)kCGWindowNumber] unsignedIntValue];
            id list = self.window == window && self.owner == front ? self.list : nil;
            if (!list || ![attribute(list, @"AXIdentifier") isEqual:@"InputMethodCandidateList"])
                list = [self identify:r owner:front];
            if (!list) continue;
            if (self.window != window || self.owner != front || ![list isEqual:self.list]) self.total = 0;
            self.window = window;
            self.owner = front;
            self.list = list;
            return [self page:list];
        }
    }
    self.window = 0; self.list = self.anchor = nil; self.total = 0; self.owner = 0;
    return @[];
}

// AppKit exposes the active marked range on its focused text control. Read
// only the range metadata, never the field contents. Other editors can omit it.
static BOOL getMarkedLength(id field, CFIndex *length)
{
    id value = attribute(field, @"AXTextInputMarkedRange");
    CFRange range;
    if (!value || CFGetTypeID((__bridge CFTypeRef)value) != AXValueGetTypeID() ||
        !AXValueGetValue((__bridge AXValueRef)value,kAXValueCFRangeType,&range)) return NO;
    *length = range.location < 0 || range.location == NSNotFound ? 0 : range.length;
    return YES;
}

static BOOL panelIsOpen(CGWindowID window, pid_t owner)
{
    NSArray *info = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow,window));
    for (NSDictionary *w in info) if ([w[(__bridge id)kCGWindowNumber] unsignedIntValue] == window &&
        [w[(__bridge id)kCGWindowOwnerPID] intValue] == owner &&
        [w[(__bridge id)kCGWindowIsOnscreen] boolValue]) return YES;
    return NO;
}

// The Apple Notes editing view may omit both app-level AX focus attributes
// while its remote IME panel owns interaction. Keep the foreground document
// window's WindowServer identity even in that case; never read its title/text.
static CGWindowID frontDocument(pid_t owner)
{
    NSArray *wins=CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly |
                                     kCGWindowListExcludeDesktopElements,kCGNullWindowID));
    for (NSDictionary *w in wins) {
        if ([w[(__bridge id)kCGWindowOwnerPID] intValue]==owner &&
            [w[(__bridge id)kCGWindowLayer] intValue]==0)
            return [w[(__bridge id)kCGWindowNumber] unsignedIntValue];
    }
    return 0;
}

- (id)editingFocus:(id)host owner:(pid_t)owner
{
    for (id source in @[host,self.system]) {
        id el=attribute(source,@"AXFocusedUIElement");
        if (!el) continue;
        pid_t pid=0;
        if (AXUIElementGetPid((__bridge AXUIElementRef)el,&pid)==kAXErrorSuccess && pid==owner)
            return el;
    }
    return nil;
}

- (id)editingWindow:(id)host field:(id)field
{
    return attribute(field,@"AXWindow") ?: attribute(host,@"AXFocusedWindow");
}

// Only used after pressing a known candidate. Ask for exactly that short
// marked range; no surrounding document is accessed, copied, or logged.
static BOOL markedEquals(id field, NSString *word)
{
    id value = attribute(field, @"AXTextInputMarkedRange");
    CFRange r;
    if (!value || CFGetTypeID((__bridge CFTypeRef)value) != AXValueGetTypeID() ||
        !AXValueGetValue((__bridge AXValueRef)value,kAXValueCFRangeType,&r) ||
        r.location < 0 || r.length <= 0 || (NSUInteger)r.length != word.length) return NO;
    CFTypeRef text = NULL;
    AXError error = AXUIElementCopyParameterizedAttributeValue((__bridge AXUIElementRef)field,
        kAXStringForRangeParameterizedAttribute, (__bridge CFTypeRef)value, &text);
    return error == kAXErrorSuccess && [CFBridgingRelease(text) isEqual:word];
}

- (void)endPick:(const char *)reason
{
    traceAction(reason);
    void (^finish)(void)=self.pick.onFinish;
    self.pick = nil;
    if (finish) finish();
}
- (void)tickPick
{
    CandidatePick *pick = self.pick;
    if (!pick) return;
    if (NSProcessInfo.processInfo.systemUptime > pick.deadline) { [self endPick:"timeout"]; return; }
    if (IsSecureEventInputEnabled() || !appleJapaneseSelected() ||
        NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier != pick.owner) {
        [self endPick:"owner-or-input-changed"]; return;
    }
    id field = [self editingFocus:pick.host owner:pick.owner];
    id window = [self editingWindow:pick.host field:field];
    if ((pick.document && frontDocument(pick.owner)!=pick.document) ||
        (pick.field && ![field isEqual:pick.field]) || (pick.window && ![window isEqual:pick.window]) ||
        [attribute(field,@"AXSubrole") isEqual:@"AXSecureTextField"]) { [self endPick:"focus-changed"]; return; }

    id target = pick.row[@"element"];
    NSUInteger index = [pick.row[@"index"] unsignedIntegerValue];
    BOOL open = panelIsOpen(pick.panel,pick.owner);
    if (pick.pressed) {
        CFIndex length = 0;
        BOOL available = getMarkedLength(field,&length);
        if (!open && (!available || !length)) { [self endPick:"native-already-committed"]; return; }
        if (!open && available && length > 0 &&
            markedEquals(field,pick.row[@"text"])) {
            [self endPick:FlickPostEditorKey(pick.owner,kVK_Return) ? "return-after-native-selection" : "return-post-failed"]; return;
        }
    } else {
        if (!open || ![self readRows].count || self.owner != pick.owner || self.window != pick.panel ||
            ![self.list isEqual:pick.list] || ![[axChildren(self.list,index,1) firstObject] isEqual:target] ||
            ![pick.row[@"text"] isEqual:candidateText(target)]) { [self endPick:"panel-or-target-changed"]; return; }
        id selected = [attribute(self.list,@"AXSelectedChildren") firstObject];
        if ([selected isEqual:target]) {
            if (!FlickPostEditorKey(pick.owner,kVK_Return)) { [self endPick:"return-post-failed"]; return; }
            // Some apps close only the candidate popup on first Return.
            // Re-check restored editing focus and the exact marked candidate
            // before deciding whether another Return would commit or insert.
            pick.pressed = YES;
            pick.pressSucceeded = NO;
            traceAction("return-verified-row");
        } else if (!pick.triedDirect) {
            pick.triedDirect = YES;
            CFIndex length = 0;
            if (pick.field && field && getMarkedLength(field,&length) && length > 0) {
                AXUIElementSetMessagingTimeout((__bridge AXUIElementRef)target,0.25);
                AXError result = AXUIElementPerformAction((__bridge AXUIElementRef)target,kAXPressAction);
                if (result == kAXErrorSuccess || result == kAXErrorCannotComplete) {
                    pick.pressed = YES;
                    pick.pressSucceeded = result == kAXErrorSuccess;
                    traceAction(pick.pressSucceeded ? "native-selection" : "native-selection-timeout");
                }
            }
            if (!pick.pressed) {
                Boolean settable=false;
                if (AXUIElementIsAttributeSettable((__bridge AXUIElementRef)self.list,kAXSelectedChildrenAttribute,&settable) == kAXErrorSuccess && settable)
                    AXUIElementSetAttributeValue((__bridge AXUIElementRef)self.list,kAXSelectedChildrenAttribute,(__bridge CFArrayRef)@[target]);
                traceAction("open-list-navigation");
            }
        } else if (!pick.pressed && (!pick.awaitingRow || ![pick.awaitingRow isEqual:selected])) {
            if (!selected || self.anchorIndex == NSNotFound || self.anchorIndex == index || pick.moves++ >= 96) {
                [self endPick:"no-selected-index"]; return;
            }
            if (pick.awaitingRow && self.anchorIndex != pick.expectedIndex) { [self endPick:"selection-changed"]; return; }
            NSInteger delta = self.anchorIndex < index ? 1 : -1;
            pick.expectedIndex = (NSUInteger)((NSInteger)self.anchorIndex+delta);
            pick.awaitingRow = selected;
            if (!FlickPostEditorKey(pick.owner, delta>0 ? kVK_DownArrow : kVK_UpArrow)) { [self endPick:"arrow-post-failed"]; return; }
        }
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,12*NSEC_PER_MSEC),dispatch_get_main_queue(),^{
        if (self.pick == pick) [self tickPick];
    });
}

- (BOOL)commitRow:(NSDictionary *)row
{
    if (self.pick || !CGPreflightPostEventAccess()) { traceAction("busy-or-post-not-allowed"); return NO; }
    CandidatePick *p = [CandidatePick new];
    p.owner=self.owner; p.panel=self.window; p.list=self.list; p.row=row;
    p.host = CFBridgingRelease(AXUIElementCreateApplication(p.owner));
    p.field = [self editingFocus:p.host owner:p.owner];
    if ([attribute(p.field,@"AXSubrole") isEqual:@"AXSecureTextField"]) { traceAction("secure-field"); return NO; }
    NSString *role = attribute(p.field,@"AXRole");
    if ([role isEqual:@"AXButton"] || [role isEqual:@"AXList"] || [role isEqual:@"AXWindow"]) p.field=nil;
    p.window = p.field ? [self editingWindow:p.host field:p.field] : nil;
    p.document = frontDocument(p.owner);
    if ((!p.document && (!p.field || !p.window)) || [attribute(p.field,@"AXSubrole") isEqual:@"AXSecureTextField"]) {
        traceAction("no-safe-target-window"); return NO;
    }
    if (!p.field || !p.window) traceAction("guarded-panel-without-editor-focus");
    p.deadline = NSProcessInfo.processInfo.systemUptime + 3.0;
    self.pick = p;
    [self tickPick];
    return YES;
}

- (BOOL)perform:(unsigned)act expected:(NSArray *)rows
{
    if (!rows.count || ![[self readRows] isEqual:rows]) { traceAction("displayed-rows-stale"); return NO; }
    if (act == CANDIDATE_NEXT || act == CANDIDATE_PREVIOUS) {
        if (act == CANDIDATE_NEXT && self.first + Slots < self.total) self.first += Slots;
        if (act == CANDIDATE_PREVIOUS) self.first = self.first >= Slots ? self.first-Slots : 0;
        return YES;
    }
    return act < rows.count && [self commitRow:rows[act]];
}

@end

// Keep just the newest snapshot while IOKit is writing a frame over Bluetooth.
// A disappearing panel can therefore clear a single in-flight frame immediately
// afterwards, even if the user changed candidates many times in the meantime.
@interface CandidateOutput : NSObject
@property(nonatomic) dispatch_queue_t queue;
@property(nonatomic,copy) NSArray<NSDictionary *> *desired, *sent;
@property(nonatomic,copy) NSDictionary *desiredContext, *sentContext;
@property(nonatomic) uint32_t generation;
@property(nonatomic) BOOL busy;
@property(nonatomic) pid_t owner;
@property(nonatomic) unsigned sentView;
@property(nonatomic) NSUInteger insertionOrigin;
@property(nonatomic) NSTimeInterval nextRenew, nextActionPoll;
@property(nonatomic) uint32_t desiredToken, sentToken, fieldCookie, attemptedCookie;
@property(nonatomic) uint16_t attemptedSeq;
@property(nonatomic) BOOL inserted;
@property(nonatomic,strong) id insertionField;
// Accessed only on the serial HID queue.
@property(nonatomic,strong) FlickDraftSpan *span;
@property(nonatomic,copy) NSDictionary *previewContext;
@property(nonatomic) uint32_t previewCookie;
@property(nonatomic) uint16_t seenPreview;
@property(nonatomic) BOOL previewConflict, rejectedCommit, previewSkipped;
@property(atomic,copy) NSDictionary *editingBase;
@property(nonatomic,strong) dispatch_source_t inputTimer;
@property(nonatomic) NSTimeInterval targetChecked;

@property(nonatomic,copy) void (^onReading)(pid_t owner,id field,uint32_t hash,unsigned length);
@property(nonatomic,copy) void (^onAction)(uint32_t token, unsigned action, uint16_t sequence);
- (void)submit:(NSArray<NSDictionary *> *)rows context:(NSDictionary *)context owner:(pid_t)owner token:(uint32_t)token;
- (void)service;
- (void)setFastInput:(BOOL)enabled;
- (void)close;
@end

@implementation CandidateOutput
- (void)setFastInput:(BOOL)enabled
{
    if (!enabled) {
        if (self.inputTimer) dispatch_source_cancel(self.inputTimer);
        self.inputTimer=nil;
        return;
    }
    if (self.inputTimer) return;
    // Keep USB reads independent of the main thread's paragraph and AX calls.
    // Never extend a stalled target indefinitely or wake a sleeping editor.
    dispatch_source_t timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,self.queue);
    __weak CandidateOutput *weak=self;
    dispatch_source_set_event_handler(timer,^{
        CandidateOutput *out=weak;
        if (!out || candidate_hid_connection()!=FLICK_USB || !device_hid_local_mode()) return;
        @synchronized(out) {
            if (!out.fieldCookie || out.busy ||
                NSProcessInfo.processInfo.systemUptime-out.targetChecked>0.15) return;
        }
        [out service];
    });
    dispatch_source_set_timer(timer,dispatch_time(DISPATCH_TIME_NOW,10*NSEC_PER_MSEC),10*NSEC_PER_MSEC,NSEC_PER_MSEC);
    self.inputTimer=timer;
    dispatch_resume(timer);
}
- (instancetype)init
{
    if ((self = [super init])) {
        _queue = dispatch_queue_create("flick.candidate-output", DISPATCH_QUEUE_SERIAL);
        _desired = @[]; _sent = @[];
    }
    return self;
}

- (void)submit:(NSArray<NSDictionary *> *)rows context:(NSDictionary *)context owner:(pid_t)owner token:(uint32_t)token
{
    id target=context[@"field"] ?: FlickFocusedInsertionField(owner);
    @synchronized (self) {
        if ((self.owner && self.owner != owner) || (self.desiredContext && !context) ||
            (self.desired.count && !rows.count && !context))
            self.generation = candidate_hid_invalidate();
        if (self.owner!=owner || (target!=self.insertionField && ![self.insertionField isEqual:target]))
            self.fieldCookie=target ? arc4random_uniform(UINT32_MAX)+1u : 0;
        self.insertionField=target;
        self.targetChecked=NSProcessInfo.processInfo.systemUptime;
        self.owner = owner;
        self.desiredContext = context;
        self.desired = rows;
        self.desiredToken = token;
    }
    [self service];
}

- (void)service
{
    @synchronized (self) {
        if (self.busy) return;
        self.busy = YES;
    }
    dispatch_async(self.queue, ^{
        for (;;) {
            @autoreleasepool {
                NSArray *snapshot;
                NSDictionary *editor;
                uint32_t snapshotToken, generation;
                pid_t frameOwner;uint32_t cookie;id target;
                @synchronized (self) {
                    snapshot = self.desired; editor = self.desiredContext;
                    snapshotToken = self.desiredToken; generation = self.generation; frameOwner=self.owner;cookie=self.fieldCookie;target=self.insertionField;
                }
                NSDictionary *observedEditor=editor;
                BOOL visible = editor != nil || snapshot.count != 0;
                NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
                BOOL sameContext = editor == self.sentContext || [editor isEqual:self.sentContext];
                BOOL changed = snapshotToken != self.sentToken || ![snapshot isEqual:self.sent] || !sameContext;
                // Never publish a pre-sleep window to a newly awakened board.
                // Probe without a target until the main thread has freshly read focus.
                if (device_hid_local_mode() && candidate_hid_connection()==FLICK_WAITING) {
                    uint8_t ignored[DEVICE_TEXT_MAX+1]; uint16_t seq; bool draft;
                    device_hid_text(0,false,0,&draft,&seq,ignored);
                    self.sentToken=0; self.nextRenew=0;
                    @synchronized(self) { self.busy=NO; }
                    return;
                }
                if (now>=self.nextActionPoll) {
                    uint8_t bytes[DEVICE_TEXT_MAX+1];
                    uint16_t seq;
                    if (self.previewCookie!=cookie) {
                        self.previewCookie=cookie;self.span=nil;self.previewContext=nil;
                        self.previewConflict=NO;self.previewSkipped=NO;self.seenPreview=0;
                    }
                    BOOL draft=NO;
                    BOOL previews=cookie && target && !editor[@"marked"] && !editor[@"selected"];
                    if (device_hid_text(cookie,previews || self.span,self.seenPreview,&draft,&seq,bytes)) {
                        NSString *word=[NSString stringWithUTF8String:(const char *)bytes];
                        BOOL memo=[target isKindOfClass:FlickMemo.class];
                        if (memo) {
                            self.seenPreview=draft ? seq : 0;
                            dispatch_async(dispatch_get_main_queue(),^{
                                if (cookie!=self.fieldCookie || target!=self.insertionField || IsSecureEventInputEnabled()) return;
                                BOOL ok=[(FlickMemo *)target apply:word draft:draft cookie:cookie sequence:seq];
                                if (!draft) dispatch_async(self.queue,^{
                                    if (ok) device_hid_ack(cookie,seq);
                                    else device_hid_conflict(cookie,seq);
                                });
                            });
                        } else if (draft) {
                            BOOL first=!self.span && !self.previewSkipped;
                            self.seenPreview=seq;
                            if (first && !self.span && word.length && previews) {
                                self.span=[FlickDraftSpan atCaret:target matchingContext:editor];
                                self.previewSkipped=self.span==nil;
                                if (self.span) self.previewContext=editor;
                            }
                            if (self.span && !self.previewConflict) {
                                self.previewConflict=!word || ![self.span replaceWith:word];
                            }
                            if (word && !word.length) {
                                self.span=nil;self.previewContext=nil;self.previewConflict=NO;self.previewSkipped=NO;
                            }
                        } else if (cookie!=self.attemptedCookie || seq!=self.attemptedSeq) {
                            self.attemptedCookie=cookie;self.attemptedSeq=seq;
                            NSUInteger origin=NSNotFound;
                            if (self.span) {
                                self.inserted=!self.previewConflict && word && [self.span replaceWith:word];
                                if (!self.inserted) self.previewConflict=YES;
                            } else self.inserted=FlickPostDeviceText(target,word,&origin);
                            self.insertionOrigin=origin;
                            // A failed one-shot insertion cannot be retried as a new edit.
                            // Release it to the device's explicit recovery action instead.
                            self.rejectedCommit=!self.inserted;
                        }
                        if (!memo && !draft && self.inserted && (self.span || FlickDeviceTextIsVisible(target,word,self.insertionOrigin))) {
                            device_hid_ack(cookie,seq);
                            self.previewSkipped=NO;
                            self.span=nil;self.previewContext=nil;self.seenPreview=0;
                        } else if (!memo && !draft && self.rejectedCommit) {
                            device_hid_conflict(cookie,seq);
                            self.span=nil;self.previewContext=nil;self.previewConflict=NO;
                        }
                    }
                    if (self.editingBase!=self.previewContext) self.editingBase=self.previewContext;
                    self.nextActionPoll=now+(candidate_hid_connection()==FLICK_USB ? 0.008 : 0.017);
                    unsigned value=0;
                    uint32_t hash=0;
                    uint16_t sequence=0;
                    // The ESP32 handles its own candidate taps, reading and newline.
                    flick_feature_t event=device_hid_local_mode() ? FLICK_FEATURE_NONE :
                        candidate_hid_read_feature(&value,&hash,&sequence);
                    if (event==FLICK_FEATURE_TAP) {
                        if (hash==snapshotToken && self.sentToken==snapshotToken)
                            dispatch_async(dispatch_get_main_queue(),^{ if (self.onAction) self.onAction(snapshotToken,value,sequence); });
                        else if (value<Slots) { traceAction("stale-at-receipt"); candidate_hid_ack(hash,sequence); }
                    }
                    if (event==FLICK_FEATURE_READING && editor[@"field"])
                        dispatch_async(dispatch_get_main_queue(),^{ if (self.onReading) self.onReading(frameOwner,editor[@"field"],hash,value); });
                }
                // The device overlays its own draft on the original caret context.
                if (self.span && self.previewCookie==cookie && self.previewContext) {
                    editor=self.previewContext;
                    sameContext=[editor isEqual:self.sentContext];
                    changed=snapshotToken!=self.sentToken || ![snapshot isEqual:self.sent] || !sameContext;
                }
                unsigned viewPage=device_hid_view_page(cookie);
                changed |= viewPage!=self.sentView;
                if (device_hid_local_mode() && candidate_hid_connection()==FLICK_WAITING) {
                    // No delta base survives display sleep or a trip to the pad.
                    self.sentToken=0;
                    self.nextRenew=0;
                } else if (!visible && changed) {
                    candidate_hid_clear();
                    self.sentView=viewPage; self.sent = @[]; self.sentContext = nil; self.sentToken = snapshotToken;
                    self.nextRenew = 0;
                } else if (visible && (changed || now >= self.nextRenew)) {
                    BOOL ok = !changed && candidate_hid_keepalive();
                    if (!ok) {
                        NSData *bits = (editor && cookie && !snapshot.count && device_hid_inline_editor())
                            ? FlickInlineEditorPage(editor,cookie,viewPage) : FlickEditorRaster(editor,snapshot);
                        ok = bits && candidate_hid_send(bits.bytes, snapshotToken, snapshot.count != 0, generation);
                    }
                    if (ok) { self.sentView=viewPage; self.sent = snapshot; self.sentContext = editor; self.sentToken = snapshotToken; }
                    self.nextRenew = now + 0.8;
                }
                @synchronized (self) {
                    if (generation == self.generation && snapshotToken == self.desiredToken &&
                        [snapshot isEqual:self.desired] &&
                        (observedEditor == self.desiredContext || [observedEditor isEqual:self.desiredContext])) { self.busy = NO; return; }
                }
            }
        }
    });
}

- (void)close
{
    [self setFastInput:NO];
    @synchronized (self) {
        self.desired=@[];self.desiredContext=nil;self.insertionField=nil;
        self.fieldCookie=0;self.owner=0;self.desiredToken=0;
        self.generation=candidate_hid_invalidate();
    }
    dispatch_sync(self.queue, ^{
        candidate_hid_disconnect();
        self.span=nil;self.previewContext=nil;self.previewCookie=0;self.editingBase=nil;
        self.sent=@[];self.sentContext=nil;self.sentToken=0;self.nextRenew=0;
    });
}
@end

@interface CandidateApp : NSObject <NSApplicationDelegate>
@property(nonatomic,strong) CandidateReader *reader;
@property(nonatomic,strong) CandidateOutput *output;
@property(nonatomic,strong) NSStatusItem *item;
@property(nonatomic,copy) NSArray *displayed, *commitTargets;
@property(nonatomic) uint32_t token, committedToken;
@property(nonatomic) NSTimeInterval nextLinkCheck, nextEditorPoll;
@property(nonatomic) BOOL linked, trusted, waitingForFocus;
@property(nonatomic,strong) NSMenuItem *status, *settings;
@property(nonatomic,strong) FlickMemo *memo;
@property(nonatomic) BOOL memoActive;
@property(nonatomic,strong) id displayActivity;
@property(nonatomic) pid_t lastOwner;
@property(nonatomic,strong) id displayedField;
@property(nonatomic,strong) FlickTypingChoices *typing;

@end

// When the reading and its verified replacement span are known, native AX
// presentation metadata can change without changing what any slot commits.
static BOOL sameCandidateActions(NSArray *rows, NSArray *targets, NSArray *previous, NSArray *priorTargets)
{
    if (![targets isEqual:priorTargets]) return NO;
    if (!targets.count) return [rows isEqual:previous];
    // Paging still belongs to either the native panel or our local dictionary.
    return (rows.firstObject[@"reading"] != nil) == (previous.firstObject[@"reading"] != nil);
}

@implementation CandidateApp
- (BOOL)applicationShouldHandleReopen:(NSApplication *)application hasVisibleWindows:(BOOL)visible
{
    (void)application; (void)visible;
    if (!self.trusted || self.memo) [self openMemo:nil];
    else [self rescan:nil];
    return NO;
}
- (void)openMemo:(id)sender
{
    (void)sender;
    if (!self.memo) self.memo=[FlickMemo new];
    [self.memo open];
    self.nextLinkCheck=self.nextEditorPoll=0;
}
- (void)showState:(NSString *)state
{
    self.settings.hidden=self.trusted;
    if ([self.status.title isEqual:state]) return;
    self.status.title=state;
    self.item.button.toolTip=state;
    self.item.button.image=[NSImage imageWithSystemSymbolName:self.trusted ? @"character.bubble" : @"exclamationmark.triangle"
                                    accessibilityDescription:state];
    if (getenv("FLICK_CANDIDATE_DIAG")) fprintf(stderr,"receiver-state %s\n",state.UTF8String);
}
- (void)openSettings:(id)sender
{
    (void)sender;
    AXIsProcessTrustedWithOptions((__bridge CFDictionaryRef)
        @{(__bridge NSString *)kAXTrustedCheckOptionPrompt:@YES});
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"]];
}
- (void)rescan:(id)sender
{
    (void)sender;
    self.nextLinkCheck=self.nextEditorPoll=0;
    // Reopen the transport without discarding the guarded span in the same editor.
    dispatch_async(self.output.queue,^{
        candidate_hid_disconnect();
        self.output.sentToken=0;
        self.output.nextRenew=0;
    });
}
- (void)stopReceiving
{
    [self.output close];
    [self.memo endSession];
    self.linked=NO;
    self.displayedField=nil;self.lastOwner=0;self.token=0;
    self.displayed=@[];self.commitTargets=@[];
    if (self.displayActivity) {
        [NSProcessInfo.processInfo endActivity:self.displayActivity];
        self.displayActivity=nil;
    }
}
- (void)handleAction:(unsigned)action token:(uint32_t)token
{
    traceAction(action < Slots ? "received-tap" : "received-swipe");
    if (token != self.token) { traceAction("display-token-stale"); return; }
    if (action<Slots && (token==self.committedToken || self.reader.pick)) { traceAction("already-consumed-or-busy"); return; }
    pid_t owner = self.lastOwner;
    if (!owner || owner != NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier ||
        IsSecureEventInputEnabled()) return;
    NSDictionary *editor = FlickEditorContextForCandidatePanel(self.reader.window && self.reader.owner == owner);
    id field = editor[@"field"];
    if (action == CANDIDATE_NEWLINE) {
        if (field && [field isEqual:self.displayedField] && !self.reader.pick)
            FlickInsertLineBreak(field);
        return;
    }
    // A tap has one commit owner even when the native candidate list opens
    // between the final kana and finger-up. Bind the visible word to its reading.
    if (action<Slots && self.commitTargets.count && field && [field isEqual:self.displayedField] &&
        appleJapaneseSelected() && FlickEditorIsFocused(field)) {
        if (FlickCommitTypingSlot(self.commitTargets,self.token,token,action,field,^BOOL {
            return appleJapaneseSelected() && FlickEditorIsFocused(field);
        })) {
            traceAction("typing-applied");
            self.committedToken=token;
            [self.typing finish];
        } else traceAction("typing-not-applied");
        [self poll:nil];
        return;
    }
    if (self.displayed.firstObject[@"reading"]) {
        if (action<Slots) traceAction("typing-focus-unavailable");
        if ([field isEqual:self.displayedField] && appleJapaneseSelected() &&
            (action==CANDIDATE_NEXT || action==CANDIDATE_PREVIOUS))
            [self.typing movePage:action==CANDIDATE_NEXT ? 1 : -1];
        [self poll:nil];
        return;
    }
    NSArray *native = [self.reader readRows];
    if (native.count != self.displayed.count ||
        ![[NSSet setWithArray:native] isEqual:[NSSet setWithArray:self.displayed]]) return;
    if (action < Slots) {
        if (action >= self.displayed.count) return;
        action = (unsigned)[native indexOfObject:self.displayed[action]];
    }
    if ([self.reader perform:action expected:native]) [self poll:nil];
}
- (void)applicationDidFinishLaunching:(NSNotification *)notice
{
    (void)notice;
    self.typing = [[FlickTypingChoices alloc] initWithDictionary:[NSBundle.mainBundle pathForResource:@"words" ofType:@"sqlite3"]];
    self.output = [CandidateOutput new];
    __weak CandidateApp *weakSelf = self;
    self.output.onReading = ^(pid_t owner,id field,uint32_t hash,unsigned length) {
        CandidateApp *app=weakSelf;
        if (owner==app.lastOwner && [field isEqual:app.displayedField])
            [app.typing observeReadingHash:hash length:length field:field];
    };
    self.output.onAction = ^(uint32_t token, unsigned action,uint16_t sequence) {
        CandidateApp *app = weakSelf;
        CandidatePick *before=app.reader.pick;
        [app handleAction:action token:token];
        if (action<Slots) {
            void (^done)(void)=^{
                dispatch_async(app.output.queue,^{ candidate_hid_ack(token,sequence); });
            };
            if (app.reader.pick && app.reader.pick!=before) app.reader.pick.onFinish=done;
            else done();
        }
    };
    self.item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    NSMenu *menu = [NSMenu new];
    self.status=[menu addItemWithTitle:@"" action:nil keyEquivalent:@""];
    [menu addItemWithTitle:@"Flick メモを開く" action:@selector(openMemo:) keyEquivalent:@""].target=self;
    self.settings=[menu addItemWithTitle:@"アクセシビリティ設定を開く…" action:@selector(openSettings:) keyEquivalent:@""];
    self.settings.target=self;
    [menu addItemWithTitle:@"端末を再接続" action:@selector(rescan:) keyEquivalent:@""].target=self;
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:@"終了" action:@selector(terminate:) keyEquivalent:@""].target = NSApp;
    self.item.menu = menu;
    [NSWorkspace.sharedWorkspace.notificationCenter addObserver:self selector:@selector(rescan:)
        name:NSWorkspaceDidWakeNotification object:nil];
    [self poll:nil];
    if ([NSProcessInfo.processInfo.arguments containsObject:@"--memo"]) [self openMemo:nil];
    NSTimer *timer = [NSTimer timerWithTimeInterval:0.020 target:self selector:@selector(poll:) userInfo:nil repeats:YES];
    [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
}
- (void)poll:(NSTimer *)timer
{
    (void)timer;
    if (stopping) { [NSApp terminate:nil]; return; }
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    BOOL memo=self.memo.focused;
    if (memo!=self.memoActive) {
        self.memoActive=memo;
        if (!memo) [self.memo endSession];
        self.nextLinkCheck=self.nextEditorPoll=0;
    }
    if (now>=self.nextLinkCheck) {
        self.trusted=AXIsProcessTrusted();
        BOOL available=(self.trusted || memo) && candidate_hid_available();
        if (!available && self.linked) [self stopReceiving];
        self.linked=available;
        self.nextLinkCheck=now+(available ? 0.8 : 0.4);
        if (!available) [self showState:(self.trusted || memo) ? @"Flick Kana の接続待ち" : @"アクセシビリティの許可が必要です"];
    }
    if (!self.linked) return;
    // Service pending text between editor snapshots without polling accessibility more often.
    if(timer && now<self.nextEditorPoll) {
        if(candidate_hid_connection()==FLICK_WAITING || !self.waitingForFocus) [self.output service];
        return;
    }
    self.nextEditorPoll=now+0.05;
    pid_t owner = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
    BOOL local=device_hid_local_mode();
    flick_connection_t connection=candidate_hid_connection();
    BOOL secure=IsSecureEventInputEnabled();
    if (local && connection==FLICK_WAITING && !secure) {
        [self.output setFastInput:NO];
        self.waitingForFocus=YES;
        if (self.displayActivity) {
            [NSProcessInfo.processInfo endActivity:self.displayActivity];
            self.displayActivity=nil;
        }
        [self showState:@"端末のキー画面を開いてください"];
        // Keep the field cookie across a short sleep. Poll the transport only.
        [self.output service];
        return;
    }
    BOOL active = owner > 0 && !secure && (self.trusted || memo);
    self.waitingForFocus=NO;
    NSArray *rows = active && !local && !memo ? [self.reader readRows] : @[];
    NSDictionary *editor=nil;
    if (active && memo) editor=self.memo.context;
    else if (active && local) {
        // During a live preview we must display the original caret context.
        // Recheck focus/protection, but avoid rebuilding every previous paragraph
        // only to discard it. Each actual edit still verifies the full span.
        NSDictionary *base=self.output.editingBase;
        if (base && owner==self.lastOwner && [base[@"field"] isEqual:FlickFocusedInsertionField(owner)])
            editor=base;
        else editor=FlickLocalDisplayContext();
    } else if (active) editor=FlickEditorContextForCandidatePanel(self.reader.window && self.reader.owner == owner);
    if (NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier != owner || IsSecureEventInputEnabled()) {
        rows = @[]; editor = nil; active=NO;
    }
    // Preserve the empty-field baseline while the device switches into kana.
    NSArray *typed = (local || memo) ? @[] : [self.typing choicesForEditor:editor];
    if (typed.count && !appleJapaneseSelected()) typed=@[];
    rows=FlickRowsForComposition(rows,typed,editor);
    if (!rows.firstObject[@"reading"] && rows.count > 1 && editor[@"marked"]) {
        NSString *literal = [editor[@"text"] substringWithRange:[editor[@"marked"] rangeValue]];
        NSUInteger idx = [[rows valueForKey:@"text"] indexOfObject:literal];
        if (idx != NSNotFound && idx > 0) {
            NSMutableArray *ordered = [rows mutableCopy];
            [ordered removeObjectAtIndex:idx];
            [ordered insertObject:rows[idx] atIndex:0];
            rows = ordered;
        }
    }
    id field = editor[@"field"];
    NSArray *targets=FlickCommitTargets(rows,typed);
    if (!self.token || owner != self.lastOwner || (field != self.displayedField && ![field isEqual:self.displayedField]) ||
        !sameCandidateActions(rows,targets,self.displayed,self.commitTargets)) {
        self.displayedField = field;
        self.token = arc4random_uniform(UINT32_MAX) + 1u;
    }
    self.commitTargets = targets;
    self.displayed = rows;
    self.lastOwner = owner;
    if (editor || rows.count) {
        if (!self.displayActivity)
            self.displayActivity=[NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiatedAllowingIdleSystemSleep
                reason:@"入力中の文字を端末に表示"];
    } else if (self.displayActivity) {
        [NSProcessInfo.processInfo endActivity:self.displayActivity];
        self.displayActivity=nil;
    }
    [self.output submit:rows context:editor owner:(active?owner:0) token:self.token];
    [self.output setFastInput:active && local && connection==FLICK_USB && self.output.insertionField!=nil];
    if (candidate_hid_open_failed()) {
        [self showState:@"端末を開けません　USB接続とMacの許可を確認"];
        return;
    }
    if (connection==FLICK_WAITING) { [self showState:@"接続を確認中"]; return; }
    NSString *route=connection==FLICK_USB ? @"USB" : @"BLE";
    NSString *state=secure ? @"保護された入力のため停止中" : editor ? @"本文表示・入力 OK" :
        self.output.insertionField ? @"入力のみ" : @"入力欄を選択してください";
    [self showState:[NSString stringWithFormat:@"%@　%@",route,state]];
}
- (void)applicationWillTerminate:(NSNotification *)notice
{
    (void)notice;
    [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:self];
    [self stopReceiving];
}
@end

int main(int argc, const char **argv)
{
    @autoreleasepool {
        BOOL probe = argc == 2 && !strcmp(argv[1], "--probe");
        BOOL check = argc == 2 && !strcmp(argv[1], "--self-test");
        BOOL memo = argc == 2 && !strcmp(argv[1], "--memo");
        if (argc != 1 && !probe && !check && !memo) return 2;
        if (check) {
            NSArray *sample = @[@{@"text":@"今日"}, @{@"text":@"京"}, @{@"text":@"11/20"}];
            NSData *a = FlickEditorRaster(nil,sample);
            NSData *b = FlickEditorRaster(nil,@[sample[0], @{@"text":@"京", @"selected":@YES}, sample[2]]);
            NSArray *targets=@[@{@"text":@"今日", @"reading":@"きょう", @"span":[NSValue valueWithRange:NSMakeRange(2,3)]}];
            NSArray *native=@[@{@"text":@"今日", @"selected":@NO}];
            NSArray *highlight=@[@{@"text":@"今日", @"selected":@YES}];
            if (!sameCandidateActions(native,targets,highlight,targets) ||
                sameCandidateActions(native,targets,highlight,@[]) ||
                sameCandidateActions(native,targets,targets,targets) ||
                sameCandidateActions(native,@[],highlight,@[])) return 1;
            // Selected marker belongs to the second slot and the bottom rows
            // in top-down storage. Check the actual bit order the board uses.
            const uint8_t *raw = b.bytes;
            if (b.length != CANDIDATE_STRIP_BYTES || !(raw[(CANDIDATE_CONTEXT_HEIGHT+54)*Stride+312/8] & (0x80u>>(312%8)))) return 1;
            if (a.length != CANDIDATE_STRIP_BYTES || b.length != CANDIDATE_STRIP_BYTES || [a isEqual:b]) return 1;
            NSDictionary *edit=@{@"text":@"今日は学校", @"caret":@2, @"marked":[NSValue valueWithRange:NSMakeRange(1,1)]};
            NSData *both=FlickEditorRaster(edit,sample);
            if (both.length != a.length || !memcmp(both.bytes,a.bytes,Stride*CANDIDATE_CONTEXT_HEIGHT) ||
                memcmp((const uint8_t *)both.bytes+Stride*CANDIDATE_CONTEXT_HEIGHT,
                       (const uint8_t *)a.bytes+Stride*CANDIDATE_CONTEXT_HEIGHT, a.length-Stride*CANDIDATE_CONTEXT_HEIGHT)) return 1;
            NSData *(^render)(NSString *,NSUInteger)=^NSData *(NSString *s,NSUInteger caret) {
                return FlickEditorRaster(@{@"text":s,@"caret":@(caret)},sample);
            };
            if (![render(@"前の行\n次の行",2) isEqual:render(@"前の行",2)] ||
                ![render(@"前の行\n次の行\n最後",5) isEqual:render(@"次の行",1)] ||
                ![render(@"前の行\r\n次の行",8) isEqual:render(@"次の行",3)] ||
                ![render(@"前の行\r\n次の行",4) isEqual:render(@"次の行",0)] ||
                ![render(@"前の行\n\n次の行",4) isEqual:render(@"",0)] ||
                ![render(@"前の行\n",4) isEqual:render(@"",0)] ||
                [render(@"",0) isEqual:a]) return 1;
            puts("editor context and candidate strip raster: OK"); return 0;
        }
        BOOL trusted = AXIsProcessTrusted();
        if (!trusted && probe) {
            fprintf(stderr, "アクセシビリティでこのアプリを許可してから、もう一度開いてください。\n");
            return 1;
        }
        CandidateReader *reader = [CandidateReader new];
        reader.system = CFBridgingRelease(AXUIElementCreateSystemWide());
        AXUIElementSetMessagingTimeout((__bridge AXUIElementRef)reader.system, 0.15);
        if (probe) {
            NSArray *rows = [reader readRows];
            NSDictionary *editor = FlickEditorContextForCandidatePanel(reader.window != 0 && reader.owner == NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier);
            printf("source=%d secure=%d front=%d candidate_panel=%d visible_rows=%lu editor=%d marked=%d\n", appleJapaneseSelected(),
                   IsSecureEventInputEnabled(), NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier,
                   reader.window != 0, (unsigned long)rows.count, editor != nil, editor[@"marked"] != nil);
            return 0;
        }
        signal(SIGINT,stop); signal(SIGTERM,stop);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
        __attribute__((objc_precise_lifetime)) CandidateApp *delegate = [CandidateApp new];
        delegate.reader = reader;
        NSApp.delegate = delegate;
        [NSApp run];
    }
    return 0;
}
