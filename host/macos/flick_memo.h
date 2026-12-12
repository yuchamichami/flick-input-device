#pragma once
#import <AppKit/AppKit.h>

// A private, unsaved text view for demonstrations. All access is on the main
// queue. Neither Accessibility nor synthetic key events are used for this view.
@interface FlickMemo : NSObject
@property(nonatomic,strong,readonly) NSWindow *window;
@property(nonatomic,strong,readonly) NSTextView *view;
- (void)open;
- (void)endSession;
- (BOOL)focused;
- (NSDictionary *)context;
- (BOOL)apply:(NSString *)word draft:(BOOL)draft cookie:(uint32_t)cookie sequence:(uint16_t)seq;
@end
