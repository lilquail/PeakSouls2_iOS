// Metal backend for the general Direct3D 11.0 / DXGI 1.0 guest runtime.
#pragma once
#import "Platform.h"
#include "d3d11_runtime.h"

@protocol PSDrawableSource
- (id<CAMetalDrawable>)nextDrawable;
@end

@interface PSMetalD3D11 : NSObject
- (instancetype)initWithDevice:(id<MTLDevice>)device width:(uint32_t)width height:(uint32_t)height;
- (PSD3D11Runtime *)runtime;
- (id<MTLTexture>)textureForHandle:(PSHandleId)handle;
- (id<MTLBuffer>)bufferForHandle:(PSHandleId)handle;
- (id<MTLTexture>)lastPresentedTexture;
- (BOOL)supportsBC;
- (uint32_t)cachedPipelineCount;
- (BOOL)attachOutput:(id<PSDrawableSource>)output;
- (NSString *)failure;
- (NSString *)displayReport;
- (NSString *)timingReport;
- (NSString *)progressSummary;
- (void)finishRendering;
- (void)setPaused:(BOOL)paused;
- (unsigned)discardReusableBuffers;
- (void)suspendOutput;
- (unsigned)displayedFrames;
- (BOOL)hasSubmittedDrawable;
- (void)shutdown;
@end
