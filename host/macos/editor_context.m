#import "editor_context.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <Carbon/Carbon.h>

static id axRead(id element, NSString *attribute)
{
    if (!element) return nil;
    CFTypeRef raw = NULL;
    AXUIElementCopyAttributeValue((__bridge AXUIElementRef)element,
                                  (__bridge CFStringRef)attribute, &raw);
    return CFBridgingRelease(raw);
}

static BOOL textRange(id value, NSRange *result)
{
    CFRange r;
    if (!value || CFGetTypeID((__bridge CFTypeRef)value) != AXValueGetTypeID() ||
        !AXValueGetValue((__bridge AXValueRef)value, kAXValueCFRangeType, &r) ||
        r.location < 0 || r.location == NSNotFound || r.length < 0 ||
        r.length > NSIntegerMax - r.location) return NO;
    *result = NSMakeRange((NSUInteger)r.location, (NSUInteger)r.length);
    return YES;
}

static NSString *textSlice(id field, NSRange span, AXError *status)
{
    *status = kAXErrorSuccess;
    if (!span.length) return @"";
    CFRange range = CFRangeMake((CFIndex)span.location, (CFIndex)span.length);
    AXValueRef argument = AXValueCreate(kAXValueCFRangeType, &range);
    if (!argument) { *status=kAXErrorFailure; return nil; }
    CFTypeRef raw = NULL;
    *status = AXUIElementCopyParameterizedAttributeValue((__bridge AXUIElementRef)field,
        kAXStringForRangeParameterizedAttribute, argument, &raw);
    id value = CFBridgingRelease(raw);
    if (*status == kAXErrorParameterizedAttributeUnsupported) {
        raw = NULL;
        *status = AXUIElementCopyParameterizedAttributeValue((__bridge AXUIElementRef)field,
            kAXAttributedStringForRangeParameterizedAttribute, argument, &raw);
        NSAttributedString *attributed = CFBridgingRelease(raw);
        if ([attributed isKindOfClass:NSAttributedString.class]) value = attributed.string;
    }
    CFRelease(argument);
    if (*status != kAXErrorSuccess) return nil;
    if ([value isKindOfClass:NSString.class] && [value length] <= span.length) return value;
    *status=kAXErrorFailure;
    return nil;
}

typedef NSString *(^RangeReader)(NSRange range, AXError *status);

static BOOL potentiallyPastEnd(AXError status)
{
    return status == kAXErrorIllegalArgument || status == kAXErrorNoValue;
}

// Apps may expose the editable range API without a document length. A clamping
// provider takes one call. A strict provider near EOF takes at most seven, all
// over the same short slice. Stop immediately on permission or provider errors.
static NSString *boundedText(NSUInteger caret, NSUInteger *count, NSUInteger *start, RangeReader read)
{
    const NSUInteger ahead=32;
    if (caret > (NSUInteger)NSIntegerMax-ahead) return nil;
    *start = caret - MIN(caret, (NSUInteger)192);
    NSUInteger left = caret-*start;
    AXError status;
    if (*count != NSNotFound) {
        if (caret > *count) return nil;
        NSUInteger length=left+MIN(*count-caret,ahead);
        NSString *text=read(NSMakeRange(*start,length), &status);
        return text && text.length==length ? text : nil;
    }
    NSString *first=read(NSMakeRange(*start,left+ahead), &status);
    if (first) {
        if (first.length < left || first.length > left+ahead) return nil;
        *count=*start+first.length+(first.length==left+ahead);
        return first;
    }
    if (!potentiallyPastEnd(status)) return nil;
    NSString *best = left ? read(NSMakeRange(*start,left), &status) : @"";
    if (!best || best.length != left) return nil;
    NSUInteger low=0, high=ahead;  // low valid, high previously rejected
    while (high-low>1) {
        NSUInteger mid=low+(high-low)/2;
        NSString *trial=read(NSMakeRange(*start,left+mid), &status);
        if (trial) {
            if (trial.length < left || trial.length > left+mid) return nil;
            low=trial.length-left; best=trial;
            if (low < mid) break;   // provider clamped this request to EOF
        } else if (potentiallyPastEnd(status)) high=mid;
        else return nil;
    }
    *count=caret+low;
    return best;
}

static NSDictionary *snippet(NSString *text, NSUInteger start, NSUInteger count,
                             NSRange selection, NSRange mark)
{
    NSUInteger end = start + text.length;
    NSUInteger caret = NSMaxRange(selection);
    if (caret < start || caret > end) return nil;
    // A bounded AX read can start inside a grapheme (e.g. emoji + ZWJ).
    // Drop its outer partial clusters. The caret has generous room on both sides.
    NSRange retained = NSMakeRange(0, text.length);
    if (text.length && start > 0) {
        NSUInteger trim = NSMaxRange([text rangeOfComposedCharacterSequenceAtIndex:0]);
        if (start + trim <= caret) { retained.location = trim; retained.length -= trim; }
    }
    if (retained.length && end < count) {
        NSUInteger last = [text rangeOfComposedCharacterSequenceAtIndex:text.length-1].location;
        if (start+last >= caret && last >= retained.location) retained.length = last - retained.location;
    }
    NSRange visible = NSMakeRange(start+retained.location, retained.length);
    NSMutableDictionary *context = [@{@"text":[text substringWithRange:retained],
                                      @"offset":@(visible.location), @"caret":@(caret-visible.location)} mutableCopy];
    NSRange ranges[] = {selection, mark};
    NSString *keys[] = {@"selected", @"marked"};
    for (unsigned i=0; i<2; ++i) {
        if (!ranges[i].length) continue;
        NSRange portion = NSIntersectionRange(ranges[i], visible);
        if (portion.length) {
            portion.location -= visible.location;
            context[keys[i]] = [NSValue valueWithRange:portion];
        }
    }
    return context;
}

// Chromium includes the generated hint and a paragraph break in the AX text
// of an empty Codex composer. The empty paragraph carries a distinct marker.
static BOOL showsComposerHint(id field, NSString *text)
{
    NSArray *classes=axRead(field,@"AXDOMClassList");
    if (![classes isKindOfClass:NSArray.class] || ![classes containsObject:@"ProseMirror"]) return NO;
    NSArray *children=axRead(field,@"AXChildren");
    if (![children isKindOfClass:NSArray.class] || children.count!=1) return NO;
    NSArray *paragraph=axRead(children.firstObject,@"AXDOMClassList");
    if (![paragraph isKindOfClass:NSArray.class] || ![paragraph containsObject:@"before:composer-placeholder"]) return NO;
    NSString *hint=axRead(field,@"AXDescription");
    if (![hint isKindOfClass:NSString.class] || !hint.length) return NO;
    NSString *rendered=[hint stringByAppendingString:@"\n"];
    return text.length && [rendered hasPrefix:text];
}

static NSDictionary *fieldSnapshot(id field)
{
    NSRange selection, marked = NSMakeRange(0,0);
    if (!textRange(axRead(field,@"AXSelectedTextRange"), &selection)) return nil;
    textRange(axRead(field,@"AXTextInputMarkedRange"), &marked);
    NSNumber *characters = axRead(field,@"AXNumberOfCharacters");
    NSUInteger count=NSNotFound;
    if ([characters isKindOfClass:NSNumber.class]) {
        if (characters.longLongValue<0 || characters.unsignedLongLongValue>(NSUInteger)NSIntegerMax) return nil;
        count=characters.unsignedIntegerValue;
    }
    NSUInteger start;
    NSString *text=boundedText(NSMaxRange(selection), &count, &start, ^NSString *(NSRange r, AXError *status) {
        return textSlice(field,r,status);
    });
    if (!text) return nil;
    NSRange current;
    if (!textRange(axRead(field,@"AXSelectedTextRange"), &current) || !NSEqualRanges(current,selection)) return nil;
    if (!NSMaxRange(selection) && !marked.length && text.length && showsComposerHint(field,text))
        return @{@"text":@"", @"offset":@0, @"caret":@0, @"placeholder":@YES};
    return snippet(text, start, count, selection, marked);
}

static id markerAttribute(id field, NSString *name, id argument)
{
    if (!argument) return nil;
    CFTypeRef result=NULL;
    AXUIElementCopyParameterizedAttributeValue((__bridge AXUIElementRef)field,
        (__bridge CFStringRef)name,(__bridge CFTypeRef)argument,&result);
    return CFBridgingRelease(result);
}

static id startMarker(id range)
{
    if (!range || CFGetTypeID((__bridge CFTypeRef)range)!=AXTextMarkerRangeGetTypeID()) return nil;
    return CFBridgingRelease(AXTextMarkerRangeCopyStartMarker((__bridge AXTextMarkerRangeRef)range));
}

static NSNumber *markerDistance(id field,id start,id end)
{
    if (!start || !end) return nil;
    id range=CFBridgingRelease(AXTextMarkerRangeCreate(NULL,(__bridge AXTextMarkerRef)start,
                                                      (__bridge AXTextMarkerRef)end));
    return markerAttribute(field,@"AXLengthForTextMarkerRange",range);
}

// ProseMirror paragraphs can share one flat AX offset at their boundary.
// Text markers retain the paragraph and the position within it. Build only
// the display snippet here; edits must continue using native field offsets.
static NSDictionary *paragraphDisplay(id field)
{
    NSArray *classes=axRead(field,@"AXDOMClassList");
    if (![classes isKindOfClass:NSArray.class] || ![classes containsObject:@"ProseMirror"]) return nil;
    NSRange selection,mark;
    if (!textRange(axRead(field,@"AXSelectedTextRange"),&selection) || selection.length ||
        (textRange(axRead(field,@"AXTextInputMarkedRange"),&mark) && mark.length)) return nil;
    id selected=axRead(field,@"AXSelectedTextMarkerRange");
    id caret=startMarker(selected);
    id block=markerAttribute(field,@"AXUIElementForTextMarker",caret);
    NSArray *blocks=axRead(field,@"AXChildren");
    if (![blocks isKindOfClass:NSArray.class]) return nil;
    NSUInteger index=NSNotFound;
    for (unsigned depth=0; block && depth<16; ++depth) {
        index=[blocks indexOfObject:block];
        if (index!=NSNotFound) break;
        if ([block isEqual:field]) return nil;
        block=axRead(block,@"AXParent");
    }
    if (index==NSNotFound || ![axRead(block,@"AXRole") isEqual:@"AXGroup"]) return nil;
    NSArray *blockClasses=axRead(block,@"AXDOMClassList");
    if ([blockClasses containsObject:@"before:composer-placeholder"]) return nil;
    id documentStart=startMarker(markerAttribute(field,@"AXTextMarkerRangeForUIElement",field));
    id range=markerAttribute(field,@"AXTextMarkerRangeForUIElement",block);
    id start=startMarker(range);
    NSNumber *base=markerDistance(field,documentStart,start), *inBlock=markerDistance(field,start,caret);
    NSNumber *size=markerAttribute(field,@"AXLengthForTextMarkerRange",range);
    if (!base || !inBlock || !size || inBlock.unsignedIntegerValue>size.unsignedIntegerValue) return nil;

    NSUInteger origin=base.unsignedIntegerValue, pos=inBlock.unsignedIntegerValue, length=size.unsignedIntegerValue;
    NSUInteger from=pos-MIN(pos,(NSUInteger)193), end=pos+MIN(length-pos,(NSUInteger)33);
    BOOL clippedRight=end<length;
    AXError error;
    NSString *part=textSlice(field,NSMakeRange(origin+from,end-from),&error);
    if (!part || part.length!=end-from) return nil;
    // ProseMirror terminates an empty paragraph or a trailing hard break with
    // a filler BR. Keep explicit breaks and supply one separator per paragraph.
    if (end==length && [part hasSuffix:@"\n"]) part=[part substringToIndex:part.length-1];
    NSMutableString *display=[part mutableCopy];
    NSUInteger cursor=MIN(pos-from,part.length);
    while (!from && index && cursor<193) {
        id previous=blocks[--index];
        id previousRange=markerAttribute(field,@"AXTextMarkerRangeForUIElement",previous);
        NSNumber *previousSize=markerAttribute(field,@"AXLengthForTextMarkerRange",previousRange);
        if (!previousSize || previousSize.unsignedIntegerValue>origin) break;
        length=previousSize.unsignedIntegerValue;
        origin-=length;
        NSUInteger take=MIN(length,193-cursor);
        NSString *tail=textSlice(field,NSMakeRange(origin+length-take,take),&error);
        if (!tail || tail.length!=take) break;
        if ([tail hasSuffix:@"\n"]) tail=[tail substringToIndex:tail.length-1];
        [display insertString:[tail stringByAppendingString:@"\n"] atIndex:0];
        cursor+=tail.length+1;
        from=length-take;
    }
    if (![selected isEqual:axRead(field,@"AXSelectedTextMarkerRange")]) return nil;
    if (!display.length) return @{@"text":@"", @"offset":@0, @"caret":@0, @"emptyParagraph":@YES};
    return snippet(display,from,from+display.length+clippedRight,NSMakeRange(from+cursor,0),NSMakeRange(0,0));
}

static BOOL fieldBelongsTo(id element, pid_t owner)
{
    pid_t actual = 0;
    return element && CFGetTypeID((__bridge CFTypeRef)element) == AXUIElementGetTypeID() &&
           AXUIElementGetPid((__bridge AXUIElementRef)element,&actual) == kAXErrorSuccess && actual == owner;
}

static BOOL plainEditor(id field)
{
    if (!field) return NO;
    NSArray *keys = @[@"AXRole", @"AXSubrole", @"AXProtectedContent", @"AXEditable"];
    CFArrayRef raw = NULL;
    AXUIElementCopyMultipleAttributeValues((__bridge AXUIElementRef)field, (__bridge CFArrayRef)keys, 0, &raw);
    NSArray *v = CFBridgingRelease(raw);
    if (v.count != keys.count || [v[1] isEqual:@"AXSecureTextField"] || [v[2] isEqual:@YES] || [v[3] isEqual:@NO]) return NO;
    BOOL ordinary = [v[0] isEqual:@"AXTextField"] || [v[0] isEqual:@"AXTextArea"] || [v[0] isEqual:@"AXComboBox"];
    return ordinary || [v[3] isEqual:@YES];
}

// Web editors can acknowledge AX writes before the renderer applies them.
static BOOL waitForEdit(BOOL (^condition)(void))
{
    NSTimeInterval deadline=NSProcessInfo.processInfo.systemUptime+0.32;
    do {
        if (condition()) return YES;
        [NSThread sleepForTimeInterval:0.008];
    } while (NSProcessInfo.processInfo.systemUptime < deadline);
    return NO;
}

static BOOL selectRange(id field, NSRange span)
{
    CFRange r=CFRangeMake(span.location,span.length);
    id value=CFBridgingRelease(AXValueCreate(kAXValueCFRangeType,&r));
    return value && AXUIElementSetAttributeValue((__bridge AXUIElementRef)field,kAXSelectedTextRangeAttribute,
        (__bridge CFTypeRef)value)==kAXErrorSuccess;
}

static BOOL insideWebEditor(id field)
{
    for (unsigned depth=0;field && depth<40;++depth,field=axRead(field,@"AXParent")) {
        id role=axRead(field,@"AXRole");
        if ([role isEqual:@"AXWebArea"]) return YES;
        if ([role isEqual:@"AXWindow"] || [role isEqual:@"AXApplication"]) break;
    }
    return NO;
}

static id editMenuCommand(id app,NSString *shortcut)
{
    // Only descend the two menu levels containing a standard Edit > Paste.
    for (id root in axRead(axRead(app,@"AXMenuBar"),@"AXChildren")) {
        for (id menu in axRead(root,@"AXChildren")) {
            for (id item in axRead(menu,@"AXChildren")) {
                if (![[axRead(item,@"AXMenuItemCmdChar") uppercaseString] isEqual:shortcut]) continue;
                NSNumber *mods=axRead(item,@"AXMenuItemCmdModifiers");
                if (mods && mods.integerValue==0) return item;
            }
        }
    }
    return nil;
}

static BOOL pasteCandidate(id menu, NSString *word, BOOL (^ready)(void), BOOL (^complete)(NSInteger *owned))
{
    NSPasteboard *board=NSPasteboard.generalPasteboard;
    NSInteger original=board.changeCount;
    NSMutableArray *saved=[NSMutableArray array];
    for (NSPasteboardItem *item in board.pasteboardItems) {
        NSPasteboardItem *copy=[NSPasteboardItem new];
        for (NSString *type in item.types) {
            NSData *data=[item dataForType:type];
            if (!data || ![copy setData:data forType:type]) return NO;
        }
        [saved addObject:copy];
    }
    NSPasteboardItem *insert=[NSPasteboardItem new];
    [insert setString:word forType:NSPasteboardTypeString];
    [insert setData:NSData.data forType:@"org.nspasteboard.TransientType"];
    if (!ready() || original!=board.changeCount) return NO;
    NSInteger owned=[board clearContents];
    @try {
        if (![board writeObjects:@[insert]]) return NO;
        owned=board.changeCount;
        // Menu validation can still report disabled before the pasteboard has text.
        if (![axRead(menu,@"AXEnabled") boolValue] || !ready() || owned!=board.changeCount) return NO;
        if (AXUIElementPerformAction((__bridge AXUIElementRef)menu,kAXPressAction)!=kAXErrorSuccess) return NO;
        return complete(&owned);
    } @finally {
        if (board.changeCount==owned) {
            [board clearContents];
            if (saved.count) [board writeObjects:saved];
        }
    }
}

static BOOL postEditorKey(pid_t pid, CGKeyCode key, CGEventFlags flags)
{
    CGEventRef down=CGEventCreateKeyboardEvent(NULL,key,true);
    CGEventRef up=CGEventCreateKeyboardEvent(NULL,key,false);
    BOOL ok=down && up;
    if (ok) {
        CGEventSetFlags(down,flags);
        CGEventSetFlags(up,flags);
        CGEventPostToPid(pid,down);
        CGEventPostToPid(pid,up);
    }
    if (down) CFRelease(down);
    if (up) CFRelease(up);
    return ok;
}

BOOL FlickPostEditorKey(pid_t pid, CGKeyCode key) { return postEditorKey(pid,key,0); }

static BOOL postCandidateText(pid_t owner, NSString *word)
{
    NSData *utf16=[word dataUsingEncoding:NSUTF16LittleEndianStringEncoding];
    if (!utf16.length) return NO;
    CGEventRef down=CGEventCreateKeyboardEvent(NULL,0,true);
    CGEventRef up=CGEventCreateKeyboardEvent(NULL,0,false);
    BOOL ok=down && up;
    if (ok) {
        CGEventSetFlags(down,0);
        CGEventSetFlags(up,0);
        CGEventKeyboardSetUnicodeString(down,word.length,utf16.bytes);
        CGEventKeyboardSetUnicodeString(up,word.length,utf16.bytes);
        CGEventPostToPid(owner,down);
        CGEventPostToPid(owner,up);
    }
    if (down) CFRelease(down);
    if (up) CFRelease(up);
    return ok;
}

// A renderer can discard a literal LF in a Unicode keyboard event. For an
// explicit line break in a multiline editor use the device's Shift+Return.
// Never emit a bare Return, including when several updates coalesce.
static BOOL postDraftText(id field,pid_t pid,NSString *s)
{
    if (![s containsString:@"\n"]) return postCandidateText(pid,s);
    if (![axRead(field,@"AXRole") isEqual:@"AXTextArea"] ||
        [axRead(field,@"AXSubrole") isEqual:@"AXSearchField"] ||
        [axRead(field,@"AXMultiline") isEqual:@NO]) return NO;
    NSArray *parts=[s componentsSeparatedByString:@"\n"];
    for(NSUInteger i=0;i<parts.count;i++) {
        if(i && (IsSecureEventInputEnabled() || !FlickEditorIsFocused(field) ||
                 !postEditorKey(pid,kVK_Return,kCGEventFlagMaskShift))) return NO;
        if([parts[i] length] && (IsSecureEventInputEnabled() || !FlickEditorIsFocused(field) ||
                               !postCandidateText(pid,parts[i]))) return NO;
    }
    return YES;
}

static BOOL candidateFailed(const char *stage)
{
    if (getenv("FLICK_CANDIDATE_DIAG")) fprintf(stderr,"candidate-action failed-at=%s\n",stage);
    return NO;
}

static BOOL confirmNativeReading(id field, NSRange span, NSString *reading, BOOL (^targetIsCurrent)(void))
{
    if (!plainEditor(field) || !reading.length || span.length!=reading.length ||
        span.location>NSIntegerMax-span.length || !targetIsCurrent() || IsSecureEventInputEnabled()) return NO;
    NSDictionary *before=fieldSnapshot(field);
    NSString *snippetText=before[@"text"];
    NSUInteger offset=[before[@"offset"] unsignedIntegerValue];
    if (!snippetText || span.location<offset || NSMaxRange(span)-offset>snippetText.length ||
        [before[@"caret"] unsignedIntegerValue]!=NSMaxRange(span)-offset) return NO;
    NSRange local=NSMakeRange(span.location-offset,span.length);
    if (![[snippetText substringWithRange:local] isEqual:reading]) return NO;
    NSRange selection=[before[@"selected"] rangeValue];
    if (selection.length && !NSEqualRanges(selection,NSIntersectionRange(selection,local))) return NO;
    pid_t owner=0;
    if (AXUIElementGetPid((__bridge AXUIElementRef)field,&owner)!=kAXErrorSuccess) return NO;
    BOOL (^matches)(NSString *)=^BOOL(NSString *replacement) {
        AXError err;
        NSString *expected=[snippetText stringByReplacingCharactersInRange:local withString:replacement];
        return [textSlice(field,NSMakeRange(offset,expected.length),&err) isEqual:expected];
    };
    BOOL (^atCaret)(NSUInteger)=^BOOL(NSUInteger position) {
        NSRange actual,mark;
        return textRange(axRead(field,@"AXSelectedTextRange"),&actual) && NSEqualRanges(actual,NSMakeRange(position,0)) &&
            (!textRange(axRead(field,@"AXTextInputMarkedRange"),&mark) || !mark.length);
    };
    BOOL (^safe)(void)=^BOOL { return targetIsCurrent() && !IsSecureEventInputEnabled(); };
    // Use the marked range directly when the editor exposes it. Blink can omit
    // it even when JapaneseIM owns the entire phrase across punctuation.
    NSRange mark;
    BOOL knownMarked=textRange(axRead(field,@"AXTextInputMarkedRange"),&mark) &&
        NSMaxRange(mark)==NSMaxRange(span) && NSIntersectionRange(mark,span).length;
    if (!knownMarked) {
        if (!safe() || !FlickPostEditorKey(owner,kVK_F7)) return NO;
        // The device's reading may be just the last word of the IME's phrase.
        // Validate the script change across the observed prefix too. The text
        // after the caret must stay identical throughout the probe.
        NSUInteger end=NSMaxRange(local);
        NSString *prefix=[snippetText substringToIndex:end];
        NSString *katakana=[prefix stringByApplyingTransform:NSStringTransformHiraganaToKatakana reverse:NO];
        NSString *tail=[snippetText substringFromIndex:end];
        BOOL converted=waitForEdit(^BOOL {
            if (!safe()) return NO;
            AXError err;
            NSString *now=textSlice(field,NSMakeRange(offset,snippetText.length),&err);
            if (now.length!=snippetText.length || katakana.length!=end ||
                ![[now substringFromIndex:end] isEqual:tail] ||
                [[now substringWithRange:local] isEqual:reading]) return NO;
            NSUInteger first=0;
            while (first<end && [now characterAtIndex:first]==[prefix characterAtIndex:first]) ++first;
            NSRange changed=NSMakeRange(first,end-first);
            return [[now substringWithRange:changed] isEqual:[katakana substringWithRange:changed]];
        });
        if (!safe()) return NO;
        if (!converted && matches(reading)) return candidateFailed("kana-round-trip-start");
        // Unwind a visible change in this editor, even after an AX timeout.
        // Only confirm if the original text, including its neighbors, is back.
        if (!FlickPostEditorKey(owner,kVK_F6) || !waitForEdit(^BOOL { return safe() && matches(reading); }))
            return candidateFailed("kana-round-trip-restore");
        if (!converted) return candidateFailed("kana-round-trip-start");
    }
    NSRange live;
    if (!safe() || !textRange(axRead(field,@"AXSelectedTextRange"),&live) ||
        NSMaxRange(live)!=NSMaxRange(span) || (live.length && !NSEqualRanges(live,NSIntersectionRange(live,span))) ||
        !FlickPostEditorKey(owner,kVK_Return)) return candidateFailed("composition-caret");
    // AX may expose the preedit and the committed text identically. Let the
    // native event queue settle, checking the original text and caret together.
    // Never move the caret as a confirmation probe in a user's draft.
    __block NSTimeInterval settledSince=0;
    BOOL settled=waitForEdit(^BOOL {
        if (!safe() || !matches(reading) || !atCaret(NSMaxRange(span))) {
            settledSince=0;
            return NO;
        }
        NSTimeInterval now=NSProcessInfo.processInfo.systemUptime;
        if (!settledSince) settledSince=now;
        return now-settledSince>=0.065;
    });
    return settled || candidateFailed("composition-settle");
}

static BOOL replaceCommittedReading(id field, NSRange span, NSString *reading, NSString *word,
                           BOOL (^targetIsCurrent)(void))
{
    if (!plainEditor(field) || IsSecureEventInputEnabled() || !word.length ||
        !span.length || span.length!=reading.length || span.location>NSIntegerMax-span.length) return NO;
    NSRange initial, mark;
    if (textRange(axRead(field,@"AXTextInputMarkedRange"),&mark) && mark.length) return NO;
    AXError error;
    if (!textRange(axRead(field,@"AXSelectedTextRange"),&initial) ||
        (initial.length && !NSEqualRanges(NSIntersectionRange(initial,span),initial)) ||
        NSMaxRange(initial)!=NSMaxRange(span) ||
        ![textSlice(field,span,&error) isEqual:reading] || !targetIsCurrent()) return NO;
    NSDictionary *before=fieldSnapshot(field);
    NSUInteger offset=[before[@"offset"] unsignedIntegerValue];
    NSString *snippetText=before[@"text"];
    if (!snippetText || span.location<offset || NSMaxRange(span)-offset>snippetText.length) return NO;
    NSRange local=NSMakeRange(span.location-offset,span.length);
    NSString *expected=[snippetText stringByReplacingCharactersInRange:local withString:word];
    BOOL (^selected)(void)=^BOOL {
        NSRange live;
        AXError err;
        return textRange(axRead(field,@"AXSelectedTextRange"),&live) && NSEqualRanges(live,span) &&
            [textSlice(field,span,&err) isEqual:reading];
    };
    NSNumber *initialCount=axRead(field,@"AXNumberOfCharacters");
    AXError endStatus;
    NSString *next=textSlice(field,NSMakeRange(offset+snippetText.length,1),&endStatus);
    BOOL atEnd=next ? !next.length : potentiallyPastEnd(endStatus);
    BOOL (^matches)(NSString *)=^BOOL(NSString *value) {
        AXError err;
        if (![textSlice(field,NSMakeRange(offset,value.length),&err) isEqual:value]) return NO;
        if ([initialCount isKindOfClass:NSNumber.class]) {
            NSNumber *count=axRead(field,@"AXNumberOfCharacters");
            return [count isKindOfClass:NSNumber.class] &&
                count.integerValue==initialCount.integerValue+(NSInteger)value.length-(NSInteger)snippetText.length;
        }
        if (!atEnd) return YES;
        NSString *extra=textSlice(field,NSMakeRange(offset+value.length,1),&err);
        return extra ? !extra.length : potentiallyPastEnd(err);
    };
    BOOL (^atCaret)(NSUInteger)=^BOOL(NSUInteger position) {
        NSRange live,pending;
        return textRange(axRead(field,@"AXSelectedTextRange"),&live) && !live.length && live.location==position &&
            (!textRange(axRead(field,@"AXTextInputMarkedRange"),&pending) || !pending.length);
    };
    NSUInteger finalCaret=span.location+word.length;
    BOOL (^applied)(void)=^BOOL { return atCaret(finalCaret) && matches(expected); };
    pid_t owner=0;
    AXUIElementGetPid((__bridge AXUIElementRef)field,&owner);
    id app=CFBridgingRelease(AXUIElementCreateApplication(owner));
    if ([word isEqual:reading]) return targetIsCurrent() && applied();
    if (!targetIsCurrent() || !selectRange(field,span) || !waitForEdit(selected)) return candidateFailed("select-reading");
    BOOL (^ready)(void)=^BOOL { return targetIsCurrent() && !IsSecureEventInputEnabled() && selected(); };
    BOOL ok=NO;
    if (ready()) {
        // Send a native text event to the verified selection. Rich editors can
        // intercept Paste or expose a disabled Edit menu while accepting typing.
        BOOL focused=FlickEditorIsFocused(field);
        id paste=!focused && insideWebEditor(field) ? editMenuCommand(app,@"V") : nil;
        if (focused) {
            ok=CGPreflightPostEventAccess() && ready() && postCandidateText(owner,word) && waitForEdit(applied);
            if (!ok) candidateFailed("native-insert");
        } else if (paste && ready()) {
            NSString *left=[snippetText stringByReplacingCharactersInRange:local withString:[reading stringByAppendingString:word]];
            NSString *right=[snippetText stringByReplacingCharactersInRange:local withString:[word stringByAppendingString:reading]];
            ok=pasteCandidate(paste,word,ready,^BOOL(NSInteger *owned) {
                // An IME can collapse the selected range while Paste is in flight.
                // Observe what the editor actually retained, including its tail.
                __block NSString *duplicated=nil;
                __block NSRange surplus;
                __block NSInteger previous=-1;
                __block NSTimeInterval since=0;
                BOOL settled=waitForEdit(^BOOL {
                    if (!targetIsCurrent() || IsSecureEventInputEnabled()) return NO;
                    NSInteger result=0;
                    if (applied()) result=1;
                    else if (atCaret(finalCaret+reading.length) && matches(left)) result=2;
                    else if ((atCaret(finalCaret) || atCaret(finalCaret+reading.length)) && matches(right)) result=3;
                    if (result!=previous) { since=NSProcessInfo.processInfo.systemUptime; previous=result; }
                    if (!result || NSProcessInfo.processInfo.systemUptime-since<0.045) return NO;
                    if (result!=1) {
                        duplicated=result==2 ? left : right;
                        surplus=NSMakeRange(result==2 ? span.location : finalCaret,reading.length);
                    }
                    return YES;
                });
                if (!settled || !duplicated) return settled;
                // Remove only a verified extra copy. Never paste the word a second time.
                NSPasteboard *board=NSPasteboard.generalPasteboard;
                id cut=editMenuCommand(app,@"X");
                if (!cut || !targetIsCurrent() || IsSecureEventInputEnabled() ||
                    board.changeCount!=*owned || !matches(duplicated) || !selectRange(field,surplus)) return NO;
                BOOL chosen=waitForEdit(^BOOL {
                    NSRange r;
                    return textRange(axRead(field,@"AXSelectedTextRange"),&r) &&
                        NSEqualRanges(r,surplus) && [axRead(field,@"AXSelectedText") isEqual:reading];
                });
                if (!chosen || !targetIsCurrent() || IsSecureEventInputEnabled() || !matches(duplicated) ||
                    board.changeCount!=*owned || ![axRead(cut,@"AXEnabled") boolValue]) return NO;
                if (AXUIElementPerformAction((__bridge AXUIElementRef)cut,kAXPressAction)!=kAXErrorSuccess) return NO;
                BOOL removed=waitForEdit(^BOOL { return matches(expected) && atCaret(surplus.location); });
                if (removed && [[board stringForType:NSPasteboardTypeString] isEqual:reading]) *owned=board.changeCount;
                if (!removed || !targetIsCurrent() || IsSecureEventInputEnabled()) return NO;
                if (surplus.location!=finalCaret && !selectRange(field,NSMakeRange(finalCaret,0))) return NO;
                return waitForEdit(applied);
            });
        }
        else if (AXUIElementSetAttributeValue((__bridge AXUIElementRef)field,kAXSelectedTextAttribute,
                                             (__bridge CFStringRef)word)==kAXErrorSuccess)
            ok=waitForEdit(applied);
    }
    if (!ok && ready()) selectRange(field,initial);
    return ok;
}

BOOL FlickEditorIsFocused(id field)
{
    pid_t owner=0;
    if (!field || AXUIElementGetPid((__bridge AXUIElementRef)field,&owner)!=kAXErrorSuccess) return NO;
    id app=CFBridgingRelease(AXUIElementCreateApplication(owner));
    id system=CFBridgingRelease(AXUIElementCreateSystemWide());
    id front=axRead(system,@"AXFocusedApplication");
    BOOL sameApp=front ? fieldBelongsTo(front,owner) :
        NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier==owner;
    return sameApp && [field isEqual:(axRead(app,@"AXFocusedUIElement") ?: axRead(system,@"AXFocusedUIElement"))];
}

id FlickFocusedInsertionField(pid_t owner)
{
    if (!owner || IsSecureEventInputEnabled() || !AXIsProcessTrusted()) return nil;
    id app=CFBridgingRelease(AXUIElementCreateApplication(owner));
    id field=axRead(app,@"AXFocusedUIElement");
    return plainEditor(field) && FlickEditorIsFocused(field) ? field : nil;
}

BOOL FlickPostDeviceText(id field,NSString *text,NSUInteger *origin)
{
    *origin=NSNotFound;
    if (!text.length || !plainEditor(field) || IsSecureEventInputEnabled() || !FlickEditorIsFocused(field)) return NO;
    AXUIElementRef target=(__bridge AXUIElementRef)field;
    NSRange selection;
    BOOL canVerify=textRange(axRead(field,@"AXSelectedTextRange"),&selection);
    Boolean writable=false;
    BOOL sent=NO;
    if (!insideWebEditor(field) && AXUIElementIsAttributeSettable(target,kAXSelectedTextAttribute,&writable)==kAXErrorSuccess && writable) {
        sent=AXUIElementSetAttributeValue(target,kAXSelectedTextAttribute,(__bridge CFStringRef)text)==kAXErrorSuccess;
    } else {
        pid_t owner=0;
        sent=AXUIElementGetPid(target,&owner)==kAXErrorSuccess && CGPreflightPostEventAccess() &&
             FlickEditorIsFocused(field) && postDraftText(field,owner,text);
    }
    if(sent && canVerify) *origin=selection.location;
    return sent;
}

BOOL FlickDeviceTextIsVisible(id field,NSString *text,NSUInteger origin)
{
    if (!FlickEditorIsFocused(field) || IsSecureEventInputEnabled()) return NO;
    if(origin==NSNotFound) return YES;
    AXError status;
    NSString *applied=textSlice(field,NSMakeRange(origin,text.length),&status);
    if(applied) return [applied isEqual:text];
    NSRange end;
    return textRange(axRead(field,@"AXSelectedTextRange"),&end) && !end.length && end.location==origin+text.length;
}

BOOL FlickInsertDeviceText(id field,NSString *text)
{
    NSUInteger origin;
    if(!FlickPostDeviceText(field,text,&origin)) return NO;
    return waitForEdit(^BOOL{ return FlickDeviceTextIsVisible(field,text,origin); });
}

BOOL FlickCommitTypingSlot(NSArray *rows, uint32_t displayedToken, uint32_t tappedToken,
                           unsigned slot, id field, BOOL (^isCurrent)(void))
{
    if (!displayedToken || displayedToken!=tappedToken || slot>=rows.count || !field || !isCurrent) return NO;
    NSDictionary *row=rows[slot];
    NSRange span=[row[@"span"] rangeValue];
    BOOL confirmed=confirmNativeReading(field,span,row[@"reading"],isCurrent);
    BOOL replaced=confirmed && replaceCommittedReading(field,span,row[@"reading"],row[@"text"],isCurrent);
    if (!replaced && getenv("FLICK_CANDIDATE_DIAG"))
        fprintf(stderr,"candidate-action %s\n",confirmed ? "replace-failed" : "confirm-failed");
    return replaced;
}

BOOL FlickInsertLineBreak(id field)
{
    if (!plainEditor(field) || ![axRead(field,@"AXRole") isEqual:@"AXTextArea"] ||
        [axRead(field,@"AXSubrole") isEqual:@"AXSearchField"] ||
        [axRead(field,@"AXMultiline") isEqual:@NO]) return NO;
    // Insert into the identified field without generating a Return key event.
    Boolean writable = false;
    AXUIElementRef target = (__bridge AXUIElementRef)field;
    return AXUIElementIsAttributeSettable(target,kAXSelectedTextAttribute,&writable) == kAXErrorSuccess &&
        writable && AXUIElementSetAttributeValue(target,kAXSelectedTextAttribute,CFSTR("\n")) == kAXErrorSuccess;
}

static CGWindowID frontDocumentID(pid_t owner)
{
    NSArray *windows = CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly |
                                           kCGWindowListExcludeDesktopElements, kCGNullWindowID));
    for (NSDictionary *w in windows) {
        if ([w[(__bridge id)kCGWindowOwnerPID] intValue] == owner && [w[(__bridge id)kCGWindowLayer] intValue] == 0)
            return [w[(__bridge id)kCGWindowNumber] unsignedIntValue];
    }
    return 0;
}

// Branded Electron builds can rename the framework. Their signed Info.plist
// still identifies the bundled ASAR through Electron's integrity metadata.
static BOOL electronBundle(NSBundle *bundle)
{
    if ([bundle.bundleIdentifier isEqual:@"org.electronjs.Electron"]) return YES;
    NSDictionary *integrity = [bundle objectForInfoDictionaryKey:@"ElectronAsarIntegrity"];
    if ([integrity isKindOfClass:NSDictionary.class] &&
        [integrity[@"Resources/app.asar"] isKindOfClass:NSDictionary.class]) return YES;
    NSURL *framework = [bundle.bundleURL URLByAppendingPathComponent:
        @"Contents/Frameworks/Electron Framework.framework/Electron Framework"];
    return framework && [NSFileManager.defaultManager fileExistsAtPath:framework.path];
}

// Electron's AXManualAccessibility and Chromium's AXEnhancedUserInterface
// expose the focused web editor. Initialization can outlast an AX call. Poll
// the real focus normally, and rate-limit retries while it is unavailable.
static void enableWebEditorTreeIfNeeded(NSRunningApplication *app, id host)
{
    static NSRunningApplication *checked;
    static BOOL eligible, manualRequested;
    static NSTimeInterval nextAttempt;
    if (IsSecureEventInputEnabled() || ![app isEqual:NSWorkspace.sharedWorkspace.frontmostApplication]) return;
    if (![checked isEqual:app]) {
        checked = app;
        BOOL chrome = [app.bundleIdentifier isEqual:@"com.google.Chrome"];
        eligible = chrome || (app.bundleURL && electronBundle([NSBundle bundleWithURL:app.bundleURL]));
        manualRequested = chrome; // Chromium exposes AXEnhancedUserInterface directly.
        nextAttempt = 0;
    }
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    if (!eligible || now < nextAttempt) return;
    nextAttempt = now + 3.0;
    AXUIElementRef target = (__bridge AXUIElementRef)host;
    if (!manualRequested) {
        AXError status = AXUIElementSetAttributeValue(target, CFSTR("AXManualAccessibility"), kCFBooleanTrue);
        manualRequested = status == kAXErrorSuccess || status == kAXErrorAttributeUnsupported ||
                          status == kAXErrorNotImplemented;
        if (status == kAXErrorSuccess) return;
    }
    id enhanced = axRead(host, @"AXEnhancedUserInterface");
    if ([enhanced isEqual:@NO] && [app isEqual:NSWorkspace.sharedWorkspace.frontmostApplication] &&
        !IsSecureEventInputEnabled())
        AXUIElementSetAttributeValue(target, CFSTR("AXEnhancedUserInterface"), kCFBooleanTrue);
}

static NSDictionary *focusedContext(BOOL ownsCandidatePanel, BOOL localDisplay)
{
    static BOOL previousLocal;
    static id host, system, lastEditor, lastWindow;
    static NSDictionary *lastSnapshot;
    static NSTimeInterval validUntil;
    static pid_t previous;
    static CGWindowID previousDocument;
    NSRunningApplication *front=NSWorkspace.sharedWorkspace.frontmostApplication;
    pid_t pid = front.processIdentifier;
    if (!pid || IsSecureEventInputEnabled() || !AXIsProcessTrusted()) {
        lastSnapshot=nil; lastEditor=nil; lastWindow=nil; previousDocument=0; return nil;
    }
    if (pid != previous || previousLocal != localDisplay) {
        previousLocal=localDisplay;
        host = CFBridgingRelease(AXUIElementCreateApplication(pid));
        AXUIElementSetMessagingTimeout((__bridge AXUIElementRef)host,0.12);
        if ([front.bundleIdentifier isEqual:@"com.google.Chrome"]) enableWebEditorTreeIfNeeded(front,host);
        previous=pid; lastSnapshot=nil; lastEditor=nil; lastWindow=nil; previousDocument=0;
    }
    if (!system) {
        system = CFBridgingRelease(AXUIElementCreateSystemWide());
        AXUIElementSetMessagingTimeout((__bridge AXUIElementRef)system,0.12);
    }
    id initialFocus = axRead(host,@"AXFocusedUIElement") ?: axRead(system,@"AXFocusedUIElement");
    id focus = initialFocus;
    if (fieldBelongsTo(focus,pid) && plainEditor(focus)) {
        id window = axRead(focus,@"AXWindow");
        if (![focus isEqual:lastEditor] || (window && ![window isEqual:lastWindow])) {
            lastSnapshot=nil; lastEditor=focus; lastWindow=window; previousDocument=frontDocumentID(pid);
        }
    } else {
        // AppKit may temporarily lose focus metadata while its IME panel owns
        // interaction. Only reuse a previously verified editor in the exact
        // same foreground document while that editor still has marked text.
        NSString *role = axRead(focus,@"AXRole");
        if (!ownsCandidatePanel && (!focus || (fieldBelongsTo(focus,pid) &&
            ([role isEqual:@"AXApplication"] || [role isEqual:@"AXWindow"] || [role isEqual:@"AXWebArea"] ||
             [role isEqual:@"AXGroup"])))) enableWebEditorTreeIfNeeded(front,host);
        BOOL panelFocus = !focus || [role isEqual:@"AXWindow"] || [role isEqual:@"AXApplication"] ||
                          ([role isEqual:@"AXList"] && [axRead(focus,@"AXIdentifier") isEqual:@"InputMethodCandidateList"]);
        NSRange marked;
        id docWindow = axRead(host,@"AXMainWindow");
        if (!ownsCandidatePanel || !panelFocus || !previousDocument || !lastWindow ||
            (docWindow && ![docWindow isEqual:lastWindow]) || previousDocument != frontDocumentID(pid) ||
            ![axRead(lastEditor,@"AXWindow") isEqual:lastWindow] || !plainEditor(lastEditor) ||
            !textRange(axRead(lastEditor,@"AXTextInputMarkedRange"),&marked) || !marked.length) {
            lastSnapshot=nil; lastEditor=nil; lastWindow=nil; previousDocument=0; return nil;
        }
        focus=lastEditor;
    }
    AXUIElementSetMessagingTimeout((__bridge AXUIElementRef)focus,0.12);
    NSDictionary *(^snapshot)(void)=^NSDictionary *{
        if (localDisplay) {
            NSDictionary *display=paragraphDisplay(focus);
            if (display) return display;
        }
        return fieldSnapshot(focus);
    };
    NSDictionary *result = snapshot();
    // A keystroke can move the caret between the two range reads. Retry once
    // in the same, still focused nonsecure field before publishing an empty row.
    if (!result && !ownsCandidatePanel && !IsSecureEventInputEnabled() &&
        pid == NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier &&
        [focus isEqual:axRead(host,@"AXFocusedUIElement")] && plainEditor(focus))
        result = snapshot();
    id finalFocus = axRead(host,@"AXFocusedUIElement") ?: axRead(system,@"AXFocusedUIElement");
    if (IsSecureEventInputEnabled() || pid != NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier ||
        (initialFocus != finalFocus && ![initialFocus isEqual:finalFocus])) {
        lastSnapshot=nil;
        return nil;
    }
    NSTimeInterval now = NSProcessInfo.processInfo.systemUptime;
    // During an IME replacement, the same focused field may briefly expose an
    // empty value or inconsistent range. Allow three polls for it to settle.
    if (![result[@"placeholder"] boolValue] && ![result[@"emptyParagraph"] boolValue] && now < validUntil && [lastSnapshot[@"text"] length] && ![result[@"text"] length] &&
        [finalFocus isEqual:lastEditor] && [axRead(finalFocus,@"AXWindow") isEqual:lastWindow] &&
        plainEditor(finalFocus)) return lastSnapshot;
    if (result) {
        NSMutableDictionary *bound = [result mutableCopy];
        bound[@"field"] = focus;
        result = bound;
    }
    lastSnapshot=result;
    validUntil=now+0.15;
    if (!result && !ownsCandidatePanel) enableWebEditorTreeIfNeeded(front,host);
    return result;
}

NSDictionary *FlickLocalDisplayContext(void)
{
    return focusedContext(NO,YES);
}

NSDictionary *FlickEditorContextForCandidatePanel(BOOL ownsCandidatePanel)
{
    return focusedContext(ownsCandidatePanel,NO);
}

NSDictionary *FlickEditorContext(void)
{
    return FlickEditorContextForCandidatePanel(NO);
}

static NSString *draftEditorValue(id field)
{
    NSString *value=axRead(field,@"AXValue");
    if (![value isKindOfClass:NSString.class] || value.length>65536) return nil;
    // An empty ProseMirror paragraph may expose its generated placeholder.
    return showsComposerHint(field,value) ? @"" : value;
}

// Own only the text inserted by this device. Surrounding text is a guard,
// never a replacement target. In particular, AXValue may include a moving
// placeholder, a title or an extra trailing newline in an otherwise empty field.
@implementation FlickDraftSpan {
    id _field;
    NSUInteger _start;
    NSString *_left, *_right, *_word, *_pending;
    BOOL _native;
}

static BOOL editableSelection(id field, NSRange *range)
{
    NSRange marked;
    return !IsSecureEventInputEnabled() && FlickEditorIsFocused(field) && plainEditor(field) &&
        !(textRange(axRead(field,@"AXTextInputMarkedRange"),&marked) && marked.length) &&
        textRange(axRead(field,@"AXSelectedTextRange"),range);
}

static NSString *spanSlice(id field,NSRange range)
{
    AXError status;
    NSString *slice=textSlice(field,range,&status);
    if (slice && slice.length==range.length) return slice;
    NSString *value=draftEditorValue(field);
    return value && NSMaxRange(range)<=value.length ? [value substringWithRange:range] : nil;
}

+ (instancetype)atCaret:(id)field matchingContext:(NSDictionary *)context
{
    if (context && ![field isEqual:context[@"field"]]) return nil;
    FlickDraftSpan *span=[self atCaret:field];
    if (!span || !context) return span;
    // Only native selections have native offsets. Paragraph display positions
    // can differ from the editor's actual offsets (e.g. between two lines).
    id classes=axRead(field,@"AXDOMClassList");
    if (context[@"offset"] && !context[@"paragraph"] &&
        !([classes isKindOfClass:NSArray.class] && [classes containsObject:@"ProseMirror"])) {
        if (span->_start!=[context[@"offset"] unsignedIntegerValue]+[context[@"caret"] unsignedIntegerValue]) return nil;
        NSString *prefix=[context[@"text"] substringToIndex:[context[@"caret"] unsignedIntegerValue]];
        if (![prefix hasSuffix:span->_left] && ![span->_left hasSuffix:prefix]) return nil;
    }
    return span;
}
+ (instancetype)atCaret:(id)field
{
    NSRange caret;
    if (!field || !editableSelection(field,&caret) || caret.length) return nil;
    AXUIElementRef element=(__bridge AXUIElementRef)field;
    Boolean writable=false;
    if (AXUIElementIsAttributeSettable(element,kAXSelectedTextRangeAttribute,&writable)!=kAXErrorSuccess || !writable) return nil;
    FlickDraftSpan *span=[self new];
    span->_native=!insideWebEditor(field) &&
        AXUIElementIsAttributeSettable(element,kAXSelectedTextAttribute,&writable)==kAXErrorSuccess && writable;
    if (!span->_native && !CGPreflightPostEventAccess()) return nil;
    span->_field=field;
    span->_start=caret.location;
    span->_word=@"";
    NSUInteger left=MIN(caret.location,32u);
    span->_left=spanSlice(field,NSMakeRange(caret.location-left,left));
    if (!span->_left) return nil;
    NSNumber *length=axRead(field,@"AXNumberOfCharacters");
    NSUInteger total=[length isKindOfClass:NSNumber.class] ? length.unsignedIntegerValue : [draftEditorValue(field) length];
    NSUInteger right=total>caret.location ? MIN(total-caret.location,16u) : 0;
    NSString *after=spanSlice(field,NSMakeRange(caret.location,right));
    if (!after) return nil;
    if (!caret.location && right && showsComposerHint(field,after)) after=@"";
    span->_right=[after isEqual:@"\n"] ? @"" : after;
    return span;
}

- (BOOL)matches:(NSString *)word selection:(NSRange)selection
{
    NSRange current;
    if (!editableSelection(_field,&current)) return NO;
    if (!NSEqualRanges(current,selection)) {
        // Chromium may report offset zero on the new blank line after a
        // hard break. Only accept a matching paragraph caret AND exact text.
        if (current.length || selection.length || _native || ![word containsString:@"\n"]) return NO;
        NSDictionary *paragraph=paragraphDisplay(_field);
        NSString *line=paragraph[@"text"];
        NSUInteger pos=[paragraph[@"caret"] unsignedIntegerValue];
        if (!line || pos>line.length || pos!=selection.location ||
            ![[line substringToIndex:pos] hasSuffix:[_left stringByAppendingString:word]]) return NO;
    }
    NSString *expected=[NSString stringWithFormat:@"%@%@%@",_left,word,_right];
    return [spanSlice(_field,NSMakeRange(_start-_left.length,expected.length)) isEqual:expected];
}

- (BOOL)settle
{
    if (!_pending) return YES;
    if (![self matches:_pending selection:NSMakeRange(_start+_pending.length,0)]) return NO;
    _word=_pending; _pending=nil;
    return YES;
}

- (BOOL)replaceWith:(NSString *)text
{
    return [self update:text waitForEditor:YES];
}

- (BOOL)preview:(NSString *)text
{
    return [self update:text waitForEditor:NO];
}

- (BOOL)awaitingEditor { return _pending!=nil; }

- (BOOL)update:(NSString *)text waitForEditor:(BOOL)wait
{
    // Never post a second event to "fix" a slow, already issued edit.
    if (!text) return NO;
    if (_pending) {
        if (wait) {
            for (int i=0;i<8 && ![self settle];++i)
                [NSThread sleepForTimeInterval:0.003];
        }
        if (![self settle]) return NO;
        if ([_word isEqual:text]) return YES;
    }
    NSRange old=NSMakeRange(_start,_word.length);
    if (![self matches:_word selection:NSMakeRange(NSMaxRange(old),0)]) return NO;
    if ([_word isEqual:text]) return YES;
    // Preserve the common grapheme prefix even for non-append conversions.
    NSUInteger keep=[_word commonPrefixWithString:text options:NSLiteralSearch].length;
    if (keep && keep<_word.length) keep=[_word rangeOfComposedCharacterSequenceAtIndex:keep].location;
    if (keep && keep<text.length) keep=[text rangeOfComposedCharacterSequenceAtIndex:keep].location;
    NSRange change=NSMakeRange(_start+keep,old.length-keep);
    NSString *replacement=[text substringFromIndex:keep];
    if (change.length && (!selectRange(_field,change) || !waitForEdit(^BOOL{
        return [self matches:self->_word selection:change];
    }))) return NO;
    AXUIElementRef field=(__bridge AXUIElementRef)_field;
    if (!FlickEditorIsFocused(_field) || IsSecureEventInputEnabled()) return NO;
    if (_native) {
        if (AXUIElementSetAttributeValue(field,kAXSelectedTextAttribute,(__bridge CFStringRef)replacement)!=kAXErrorSuccess) return NO;
    } else {
        pid_t pid;
        if (AXUIElementGetPid(field,&pid)!=kAXErrorSuccess ||
            !(replacement.length ? postDraftText(_field,pid,replacement) : FlickPostEditorKey(pid,51))) return NO;
    }
    _pending=[text copy];
    if (!wait) return [self settle];
    // Later polls can finish verification. Keep USB service independent of AX.
    for (int check=0;check<6;check++) {
        if ([self settle]) return YES;
        [NSThread sleepForTimeInterval:0.003];
    }
    return [self settle];
}
@end
