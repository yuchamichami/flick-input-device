#pragma once

#import <Foundation/Foundation.h>

NSData * _Nullable FlickInlineEditorPage(NSDictionary * _Nonnull context,uint32_t field,unsigned page);
NSData * _Nullable FlickInlineEditorRaster(NSDictionary * _Nonnull context, uint32_t field);

// Top-down, MSB-first one-bit image for the complete editor and candidates strip.
// The caret and optional marked/selected ranges index the context string in UTF-16.
NSData * _Nullable FlickEditorRaster(NSDictionary * _Nullable context,
                                     NSArray<NSDictionary *> * _Nonnull rows);
