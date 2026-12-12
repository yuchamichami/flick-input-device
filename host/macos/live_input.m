// Daily receiver for on-device composition. The Mac never runs a second IME.
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import "editor_context.h"
#import "editor_raster.h"
#import "flick_memo.h"
#include "candidate_hid.h"
#include <signal.h>

static double uptime(void) { return NSProcessInfo.processInfo.systemUptime; }
static volatile sig_atomic_t stopping;
static void stop(int sig) { (void)sig; stopping=1; }

// One immutable field identity. Only the main thread reads or changes AX text.
// The USB worker knows the session number and an immutable display snapshot.
@interface LiveField : NSObject
@property(nonatomic,strong) id target;
@property(nonatomic) pid_t owner;
@property(nonatomic) uint32_t cookie;
@property(nonatomic,strong) FlickDraftSpan *span;
@property(nonatomic,copy) NSDictionary *base;
@property(nonatomic) uint16_t lastCommit;
@property(nonatomic) BOOL accepted;
@property(nonatomic) double nextRead;
@end

@implementation LiveField
- (instancetype)initWithTarget:(id)target owner:(pid_t)owner
{
    if ((self=[super init])) {
        _target=target; _owner=owner; _cookie=arc4random_uniform(UINT32_MAX)+1;
    }
    return self;
}
- (BOOL)isMemo { return [_target isKindOfClass:FlickMemo.class]; }
- (void)refresh
{
    if (self.isMemo) { _base=[(FlickMemo *)_target context]; return; }
    if (_span || uptime()<_nextRead) return;
    NSDictionary *ctx=FlickLocalDisplayContext();
    _base=[_target isEqual:ctx[@"field"]] ? ctx : nil;
    _nextRead=uptime()+0.095;
}
- (BOOL)apply:(NSString *)text preview:(BOOL)preview seq:(uint16_t)seq
{
    if (!seq || !text || IsSecureEventInputEnabled()) return NO;
    if (!preview && seq==_lastCommit) return _accepted;
    BOOL ok=NO;
    if (self.isMemo) {
        ok=[(FlickMemo *)_target apply:text draft:preview cookie:_cookie sequence:seq];
    } else {
        if (!FlickEditorIsFocused(_target)) return NO;
        if (!_span && preview && text.length) {
            _span=[FlickDraftSpan atCaret:_target matchingContext:_base];
            if (!_span) _nextRead=0; // Retry against the next verified caret.
        }
        if (_span) ok=preview ? [_span preview:text] : [_span replaceWith:text];
        else if (preview) ok=!text.length;
        else ok=FlickInsertDeviceText(_target,text);
    }
    if (!preview) { _lastCommit=seq; _accepted=ok; }
    if (!preview || (!text.length && (ok || ![_span awaitingEditor]))) { _span=nil; _nextRead=0; }
    return ok;
}
@end

@interface LiveReceiver : NSObject
@property(nonatomic,strong,readonly) dispatch_queue_t queue;
@property(nonatomic,strong,readonly) LiveField *field;
@property(nonatomic) BOOL failed;
@end

@implementation LiveReceiver {
    // Main-thread state.
    LiveField *_retained;
    // Under @synchronized(self).
    uint32_t _cookie, _generation;
    double _checked;
    NSDictionary *_context;
    // Transport queue only.
    dispatch_source_t _timer;
    uint32_t _pollCookie;
    uint16_t _seen;
    BOOL _editing;
    NSDictionary *_sent;
    NSDictionary *_drawing;
    NSData *_pixels;
    unsigned _drawingPage;
    unsigned _sentPage;
    double _renew, _retry;
    unsigned _misses;
    uint16_t _failedSeq;
}
- (instancetype)init
{
    if ((self=[super init])) {
        _queue=dispatch_queue_create("flick.text.transport",DISPATCH_QUEUE_SERIAL);
        _generation=candidate_hid_invalidate();
    }
    return self;
}
- (void)focus:(id)target owner:(pid_t)pid
{
    if (!target || !pid || IsSecureEventInputEnabled()) {
        _field=nil;
        if (pid!=_retained.owner || IsSecureEventInputEnabled()) {
            if (_retained.isMemo) [(FlickMemo *)_retained.target endSession];
            _retained=nil;
        }
    } else {
        if (pid!=_retained.owner || ![target isEqual:_retained.target]) {
            if (_retained.isMemo) [(FlickMemo *)_retained.target endSession];
            _retained=[[LiveField alloc] initWithTarget:target owner:pid];
            self.failed=NO;
        }
        _field=_retained;
    }
    // Publish the identity first, independently of the slower display read.
    @synchronized(self) {
        if (_cookie!=_field.cookie) {
            _generation=candidate_hid_invalidate();
            _context=nil;
            _cookie=_field.cookie;
        }
        _checked=uptime();
    }
    [_field refresh];
    @synchronized(self) { _context=_field.base; }
}
- (void)deliver:(NSString *)word cookie:(uint32_t)cookie seq:(uint16_t)seq preview:(BOOL)preview
{
    // At most one edit is in flight. The next poll returns the latest entire
    // draft, so we never build a backlog of intermediate kana during a stall.
    _editing=YES;
    dispatch_async(dispatch_get_main_queue(),^{
        LiveField *field=self.field;
        BOOL same=field && field.cookie==cookie;
        BOOL ok=same && [field apply:word preview:preview seq:seq];
        BOOL waiting=same && preview && !ok && [field.span awaitingEditor];
        if (same) {
            self.failed=!ok && !waiting;
            if (!preview || !word.length || !ok || field.isMemo) {
                [field refresh];
                @synchronized(self) { self->_context=field.base; }
            }
        }
        dispatch_async(self.queue,^{
            if (!preview) {
                if (ok) device_hid_ack(cookie,seq);
                else device_hid_conflict(cookie,seq);
            }
            if (self->_pollCookie==cookie) {
                // Only verified edits advance the sequence. An intermittent AX
                // miss must not poison every subsequent character in the draft.
                if (ok || !preview) self->_seen=preview ? seq : 0;
                if (seq!=self->_failedSeq) self->_misses=0;
                self->_failedSeq=seq;
                if (ok) self->_misses=0;
                else ++self->_misses;
                self->_retry=ok || (waiting && self->_misses<=5) ? 0 :
                    uptime()+(self->_misses>5 ? 0.04 : 0.016);
            }
            self->_editing=NO;
        });
    });
}
- (void)tick
{
    if (_editing) return;
    double now=uptime();
    uint32_t cookie,generation;
    NSDictionary *context;
    @synchronized(self) {
        cookie=now-_checked<0.25 ? _cookie : 0;
        generation=_generation;
        context=cookie ? _context : nil;
    }
    if (candidate_hid_connection()==FLICK_WAITING) { cookie=0; context=nil; }
    if (cookie!=_pollCookie) {
        _pollCookie=cookie; _seen=0; _retry=0; _misses=0; _sent=nil; _renew=0;
        _drawing=nil; _pixels=nil;
        candidate_hid_clear();
    }
    bool preview=false;
    uint16_t seq=0;
    uint8_t bytes[DEVICE_TEXT_MAX+1];
    BOOL allow=cookie && !context[@"marked"] && !context[@"selected"];
    if (now>=_retry && device_hid_text(cookie,allow,_seen,&preview,&seq,bytes)) {
        [self deliver:[NSString stringWithUTF8String:(const char *)bytes] cookie:cookie seq:seq preview:preview];
        return;
    }
    if (candidate_hid_connection()==FLICK_WAITING || !cookie || !context) {
        if (_sent || _drawing) { candidate_hid_clear(); _sent=nil; _drawing=nil; _pixels=nil; }
        return;
    }
    if (now<_retry) return;
    unsigned page=device_hid_view_page(cookie);
    if (!_drawing && _sent && _sentPage==page && [_sent isEqual:context]) {
        if (now<_renew) return;
        if (candidate_hid_keepalive()) { _renew=now+0.8; return; }
    }
    if (!_pixels || _drawingPage!=page || ![_drawing isEqual:context]) {
        _drawing=context; _drawingPage=page;
        _pixels=FlickInlineEditorPage(context,cookie,page);
    }
    if (_pixels && candidate_hid_stream(_pixels.bytes,cookie,generation)) {
        _sentPage=page;_sent=context;_renew=now+0.8;
        _drawing=nil; _pixels=nil;
    }
}
- (void)start
{
    if (_timer) return;
    _timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,_queue);
    __weak LiveReceiver *weak=self;
    dispatch_source_set_event_handler(_timer,^{ @autoreleasepool{ [weak tick]; } });
    dispatch_source_set_timer(_timer,DISPATCH_TIME_NOW,6*NSEC_PER_MSEC,NSEC_PER_MSEC);
    dispatch_resume(_timer);
}
- (void)close
{
    if (_timer) { dispatch_source_cancel(_timer); _timer=nil; }
    [self focus:nil owner:0];
    dispatch_sync(_queue,^{ candidate_hid_disconnect(); self->_sent=nil; self->_pollCookie=0; });
}
@end
