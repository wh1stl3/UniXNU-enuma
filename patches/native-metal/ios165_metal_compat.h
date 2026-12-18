// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal Metal 3.1/3.2/4.0 SDK forward declarations for building NativeAdrenoMetalV2.mm
// against iPhoneOS16.5.sdk while targeting arm64-apple-ios17.0 (iPadOS 17.7.11 21H461).
#pragma once
#ifdef __OBJC__
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#if !defined(__IPHONE_17_0)
@protocol MTLAllocation <NSObject>
@property (readonly) NSUInteger allocatedSize;
@end

@protocol MTLResidencySet <NSObject>
@end

@interface MTLResidencySetDescriptor : NSObject <NSCopying>
@property (copy, nonatomic, nullable) NSString *label;
@property (nonatomic) NSUInteger initialCapacity;
@end

@protocol MTLCommandBufferResidencyCompat
@optional
- (void)useResidencySet:(id<MTLResidencySet>)residencySet;
- (void)useResidencySets:(const id<MTLResidencySet> _Nonnull[_Nonnull])residencySets count:(NSUInteger)count;
@end

static const NSUInteger MTLAttributeStrideStatic = NSUIntegerMax;

#define MTLFunctionReflection NSObject

typedef NS_ENUM(NSInteger, MTLBufferSparseTier) {
    MTLBufferSparseTierNone = 0,
    MTLBufferSparseTier1 = 1,
};

typedef NS_ENUM(NSInteger, MTLTextureSparseTier) {
    MTLTextureSparseTierNone = 0,
    MTLTextureSparseTier1 = 1,
    MTLTextureSparseTier2 = 2,
};

typedef NS_ENUM(NSInteger, MTLShaderValidation) {
    MTLShaderValidationDefault = 0,
    MTLShaderValidationEnabled = 1,
    MTLShaderValidationDisabled = 2,
};

typedef NS_ENUM(NSInteger, MTLMathMode) {
    MTLMathModeSafe = 0,
    MTLMathModeRelaxed = 1,
    MTLMathModeFast = 2,
};

typedef NS_ENUM(NSInteger, MTLMathFloatingPointFunctions) {
    MTLMathFloatingPointFunctionsFast = 0,
    MTLMathFloatingPointFunctionsPrecise = 1,
};

static const MTLDataType MTLDataTypeBFloat  = (MTLDataType)121;
static const MTLDataType MTLDataTypeBFloat2 = (MTLDataType)122;
static const MTLDataType MTLDataTypeBFloat3 = (MTLDataType)123;
static const MTLDataType MTLDataTypeBFloat4 = (MTLDataType)124;

static const MTLTextureUsage MTLTextureUsageShaderAtomic = (MTLTextureUsage)0x0020;

#endif
#endif
