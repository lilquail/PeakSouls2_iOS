// Metal backend for the general Direct3D 11.0 / DXGI 1.0 guest runtime.
#pragma once
#import "Platform.h"
#include "d3d11_runtime.h"

#define PS_MOTION_VIEWS PSMotionOff, PSMotionCoverage, PSMotionObjects, PSMotionMetalFX, PSMotionRelative
typedef enum { PS_MOTION_VIEWS } PSMotionView;
enum { PSMotionHasCamera = 1u, PSMotionHasObjects = 2u };

@interface PSMetalD3D11 : NSObject
- (instancetype)initWithDevice:(id<MTLDevice>)device width:(uint32_t)width height:(uint32_t)height
                   outputWidth:(uint32_t)outputWidth outputHeight:(uint32_t)outputHeight
                      temporal:(BOOL)temporal;
- (PSD3D11Runtime *)runtime;
- (BOOL)supportsBC;
- (uint32_t)cachedPipelineCount;
- (BOOL)attachOutput:(CAMetalLayer *)output;
- (void)requestWidth:(uint32_t)width height:(uint32_t)height completion:(void (^)(BOOL applied))completion;
- (BOOL)hasMotionViewsForWidth:(uint32_t)width height:(uint32_t)height;
- (void)setMotionView:(PSMotionView)mode;
- (unsigned)motionSources;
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
