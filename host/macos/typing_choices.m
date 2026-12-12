#import "typing_choices.h"
#import <sqlite3.h>
#import "../../main/candidate_wire.h"

static BOOL kana(unichar c) { return (c>=0x3041 && c<=0x3096) || c==0x30fc; }

// A small ya/yu/yo is part of the preceding mora (き + ょ, etc.).
static BOOL contractedPair(unichar lead, unichar small)
{
    if (small!=0x3083 && small!=0x3085 && small!=0x3087) return NO;
    return [@"きぎしじちぢにひびぴみり" rangeOfString:[NSString stringWithCharacters:&lead length:1]].location!=NSNotFound;
}

@implementation FlickTypingChoices {
    sqlite3 *_db;
    sqlite3_stmt *_lookup;
    NSDictionary *_previous;
    NSString *_reading;
    NSRange _span;
    NSArray *_words;
    NSUInteger _page;
    id _finishedField;
    NSUInteger _finishedCaret;
    id _hintField;
    uint32_t _hintHash;
    NSUInteger _hintLength;
    NSTimeInterval _hintUntil;
}
- (instancetype)initWithDictionary:(NSString *)path
{
    if ((self=[super init])) {
        if (!path || sqlite3_open_v2(path.fileSystemRepresentation,&_db,SQLITE_OPEN_READONLY,NULL)!=SQLITE_OK ||
            sqlite3_prepare_v2(_db,"SELECT words FROM terms WHERE reading=?",-1,&_lookup,NULL)!=SQLITE_OK)
            return nil;
    }
    return self;
}
- (void)dealloc { sqlite3_finalize(_lookup); sqlite3_close(_db); }
- (void)resetReading { _reading=nil; _words=nil; _page=0; }
- (void)observeReadingHash:(uint32_t)hash length:(unsigned)length field:(id)field
{
    _hintField=field; _hintHash=hash; _hintLength=length;
    _hintUntil=NSProcessInfo.processInfo.systemUptime+2.0;
}
- (void)finish
{
    _finishedField=_previous[@"field"];
    _finishedCaret=[_previous[@"offset"] unsignedIntegerValue]+[_previous[@"caret"] unsignedIntegerValue];
    _hintField=nil;
    [self resetReading];
}
- (NSArray *)lookup:(NSString *)key
{
    sqlite3_bind_text(_lookup,1,key.UTF8String,-1,SQLITE_TRANSIENT);
    NSString *words=nil;
    if (sqlite3_step(_lookup)==SQLITE_ROW)
        words=[NSString stringWithUTF8String:(const char *)sqlite3_column_text(_lookup,0)];
    sqlite3_reset(_lookup);
    return words ? [words componentsSeparatedByString:@"\t"] : @[];
}
- (void)movePage:(NSInteger)step
{
    NSInteger pages=(_words.count+2)/3;
    if (pages) _page=(NSUInteger)MAX(0,MIN(pages-1,(NSInteger)_page+step));
}
- (NSArray *)choicesForEditor:(NSDictionary *)editor
{
    NSDictionary *prev=_previous;
    _previous=editor;
    NSString *text=editor[@"text"];
    NSUInteger caret=[editor[@"caret"] unsignedIntegerValue], base=[editor[@"offset"] unsignedIntegerValue];
    BOOL verified=[_hintField isEqual:editor[@"field"]] && _hintLength && _hintLength<=caret &&
        caret<=text.length && NSProcessInfo.processInfo.systemUptime<_hintUntil;
    NSRange deviceSpan=NSMakeRange(0,0);
    if (verified) {
        deviceSpan=NSMakeRange(caret-_hintLength,_hintLength);
        verified=flick_reading_hash([text substringWithRange:deviceSpan].UTF8String)==_hintHash;
    }
    NSRange selection=[editor[@"selected"] rangeValue];
    if (!editor[@"field"] || caret>text.length || (selection.length && !editor[@"marked"] &&
        !(verified && NSEqualRanges(NSIntersectionRange(deviceSpan,selection),selection)))) {
        _hintField=nil;
        [self resetReading];
        return @[];
    }
    BOOL same=[editor[@"field"] isEqual:prev[@"field"]];
    if (!same) {
        if (![_hintField isEqual:editor[@"field"]]) _hintField=nil;
        [self resetReading];
        _finishedField=nil;
    }
    NSRange span=NSMakeRange(0,0);
    if (editor[@"marked"]) {
        span=[editor[@"marked"] rangeValue];
        if (!span.length || span.location>text.length || span.length>text.length-span.location) { [self resetReading]; return @[]; }
        if (editor[@"selected"] && !NSEqualRanges(NSIntersectionRange(span,[editor[@"selected"] rangeValue]),
                                                  [editor[@"selected"] rangeValue])) { [self resetReading]; return @[]; }
        // The IME can mark only the replacement syllable after Backspace + xyo.
        // Extend through a prefix only when it is the very reading we tracked
        // in this field, and its characters still match at the original offsets.
        if (_reading && _span.location >= base && _span.location < base+span.location &&
            base+span.location <= NSMaxRange(_span) && NSMaxRange(span)==caret) {
            NSUInteger start=_span.location-base, n=span.location-start;
            NSUInteger previousCaret=[prev[@"caret"] unsignedIntegerValue];
            BOOL continued=previousCaret<=[prev[@"text"] length] &&
                NSMaxRange(_span)==[prev[@"offset"] unsignedIntegerValue]+previousCaret &&
                [[text substringFromIndex:caret] isEqual:[prev[@"text"] substringFromIndex:previousCaret]];
            if ([[text substringWithRange:NSMakeRange(start,n)] isEqual:[_reading substringToIndex:n]] &&
                (base+span.location<NSMaxRange(_span) || continued ||
                 contractedPair([text characterAtIndex:span.location-1],[text characterAtIndex:span.location]))) {
                span=NSMakeRange(start,caret-start);
            }
        }
    } else if (same && caret) {
        NSString *old=prev[@"text"];
        NSUInteger oldCaret=[prev[@"caret"] unsignedIntegerValue], oldBase=[prev[@"offset"] unsignedIntegerValue];
        NSUInteger overlap=MAX(base,oldBase);
        if (oldCaret<=old.length && overlap<=oldBase+oldCaret && overlap<=base+caret) {
            // Track only edits at the caret; moving over pre-existing text must not arm replacement.
            NSUInteger change=overlap, common=MIN(base+caret,oldBase+oldCaret);
            while (change<common && [old characterAtIndex:change-oldBase]==[text characterAtIndex:change-base]) ++change;
            NSString *tail=[text substringFromIndex:caret], *priorTail=[old substringFromIndex:oldCaret];
            BOOL tailMatches=[tail isEqual:priorTail] || (tail.length && priorTail.length &&
                              ([tail hasPrefix:priorTail] || [priorTail hasPrefix:tail]));
            BOOL edited = change < common || base+caret != oldBase+oldCaret;
            if (tailMatches && edited && !prev[@"selected"] && !(base==oldBase && [text isEqual:old])) {
                NSUInteger start=change-base;
                if (_reading && _span.location>=base && NSMaxRange(_span)<=oldBase+oldCaret &&
                    change>=_span.location) {
                    NSUInteger pending=NSMaxRange(_span)-oldBase;
                    while (pending<oldCaret && [old characterAtIndex:pending]>='a' && [old characterAtIndex:pending]<='z') ++pending;
                    if (pending==oldCaret) start=_span.location-base;
                }
                // Romaji can be visible for a single poll before becoming kana.
                while(start<caret && !kana([text characterAtIndex:start])) ++start;
                span=NSMakeRange(start,caret-start);
            } else if (_reading && NSMaxRange(_span)<=base+caret && _span.location>=base &&
                       oldCaret==caret && [text isEqual:old] && !prev[@"marked"])
                span=NSMakeRange(_span.location-base,caret-(_span.location-base));
        }
    }
    if (verified) span=deviceSpan;
    if (!span.length || span.length>45 || NSMaxRange(span)>text.length) { [self resetReading]; return @[]; }
    // A transient romaji suffix is not a suggestion. Preserve the previous reading
    // until its next kana arrives, so typing "kyo" doesn't lose a preceding word.
    NSUInteger end=NSMaxRange(span);
    while (end>span.location && [text characterAtIndex:end-1]>='a' && [text characterAtIndex:end-1]<='z') --end;
    if (end>span.location && !kana([text characterAtIndex:end-1])) { [self resetReading]; return @[]; }
    NSUInteger start=end;
    while (start>span.location && kana([text characterAtIndex:start-1])) --start;
    if (end==start) { [self resetReading]; return @[]; }
    // The very first observed update may already contain き, e.g. after
    // the web editor gains accessibility focus. Recover its paired small
    // kana without scanning left through previously committed text.
    if (!verified && start>0 && contractedPair([text characterAtIndex:start-1],[text characterAtIndex:start]) &&
        !([_finishedField isEqual:editor[@"field"]] && base+start==_finishedCaret)) --start;
    NSString *reading=[text substringWithRange:NSMakeRange(start,end-start)];
    NSRange absolute=NSMakeRange(base+start,end-start);
    if (![_reading isEqual:reading] || !NSEqualRanges(_span,absolute)) {
        _reading=reading; _span=absolute; _page=0;
        NSArray *matches=[self lookup:reading];
        if (!matches.count && reading.length>2) {
            for (NSUInteger n=reading.length-1;n>=2;--n) {
                NSArray *stem=[self lookup:[reading substringToIndex:n]];
                if (!stem.count) continue;
                NSMutableArray *phrases=[NSMutableArray array];
                for (NSString *word in stem) [phrases addObject:[word stringByAppendingString:[reading substringFromIndex:n]]];
                matches=phrases;
                break;
            }
        }
        _words=[@[reading] arrayByAddingObjectsFromArray:matches];
    }
    if (end!=NSMaxRange(span)) return @[];
    NSMutableArray *rows=[NSMutableArray array];
    for (NSUInteger i=_page*3;i<MIN(_words.count,_page*3+3);++i)
        [rows addObject:@{@"text":_words[i],@"reading":reading,@"span":[NSValue valueWithRange:absolute]}];
    return rows;
}
@end

NSArray *FlickRowsForComposition(NSArray *native, NSArray *typed, NSDictionary *editor)
{
    if (!native.count) return typed ?: @[];
    if (!typed.count) return native;
    NSRange reading=[typed.firstObject[@"span"] rangeValue];
    NSString *literal=typed.firstObject[@"reading"];
    BOOL shorterReading=NO;
    for (NSDictionary *row in native) {
        NSString *label=row[@"text"];
        if ([label isEqual:literal]) return native;
        if (label.length && [literal hasSuffix:label]) shorterReading=YES;
    }
    if (!shorterReading && editor[@"marked"]) {
        NSRange marked=[editor[@"marked"] rangeValue];
        marked.location+=[editor[@"offset"] unsignedIntegerValue];
        if (NSEqualRanges(marked,reading)) return native;
    }
    return typed;
}

NSArray *FlickCommitTargets(NSArray *displayed, NSArray *typed)
{
    NSDictionary *source=typed.firstObject;
    if (!source || !displayed.count) return @[];
    if (displayed.firstObject[@"reading"]) return displayed;
    NSMutableArray *targets=[NSMutableArray arrayWithCapacity:displayed.count];
    for (NSDictionary *row in displayed) {
        [targets addObject:@{@"text":row[@"text"], @"reading":source[@"reading"], @"span":source[@"span"]}];
    }
    return targets;
}
