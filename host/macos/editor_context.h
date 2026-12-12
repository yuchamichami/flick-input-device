#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>

// UTF-16 offsets relative to this bounded snippet. Optional selected and marked
// entries are NSValues containing NSRanges. nil means the display must clear.
NSDictionary *FlickEditorContext(void);
// Logical paragraphs for local composition. Display offsets are not editing offsets.
NSDictionary *FlickLocalDisplayContext(void);
// Pass YES only for a verified candidate list owned by the frontmost editor.
NSDictionary *FlickEditorContextForCandidatePanel(BOOL ownsCandidatePanel);

BOOL FlickPostEditorKey(pid_t pid, CGKeyCode key);
BOOL FlickInsertLineBreak(id field);
BOOL FlickEditorIsFocused(id field);
BOOL FlickCommitTypingSlot(NSArray *rows, uint32_t displayedToken, uint32_t tappedToken,
                           unsigned slot, id field, BOOL (^isCurrent)(void));

BOOL FlickPostDeviceText(id field,NSString *text,NSUInteger *origin);
BOOL FlickDeviceTextIsVisible(id field,NSString *text,NSUInteger origin);
BOOL FlickInsertDeviceText(id field,NSString *text);

id FlickFocusedInsertionField(pid_t owner);

// One editable span in a focused field. A failed update must never be retried
// as an ordinary insertion: the editor may have applied an asynchronous event.
@interface FlickDraftSpan : NSObject
+ (instancetype)atCaret:(id)field;
+ (instancetype)atCaret:(id)field matchingContext:(NSDictionary *)context;
- (BOOL)replaceWith:(NSString *)text;
- (BOOL)preview:(NSString *)text;
- (BOOL)awaitingEditor;
@end
