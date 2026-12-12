#import <Foundation/Foundation.h>

// One in-memory input session. Never retain an old field's reading across focus changes.
@interface FlickTypingChoices : NSObject
- (instancetype)initWithDictionary:(NSString *)path;
- (NSArray *)choicesForEditor:(NSDictionary *)editor;
- (void)movePage:(NSInteger)step;
- (void)finish;
- (void)observeReadingHash:(uint32_t)hash length:(unsigned)length field:(id)field;
@end

// Native rows can refer to a single syllable while the editor contains a longer reading.
NSArray *FlickRowsForComposition(NSArray *native, NSArray *typed, NSDictionary *editor);

NSArray *FlickCommitTargets(NSArray *displayed, NSArray *typed);
