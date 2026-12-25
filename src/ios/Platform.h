#pragma once
#if __has_include(<time.h>)
#include <time.h>
#else
struct timespec { long tv_sec, tv_nsec; };
extern int clock_gettime(int, struct timespec *);
enum { CLOCK_REALTIME=0 };
#endif

// With Xcode prefer Apple's headers. Windows only needs the public declarations
// used by this probe. All the implementations are supplied by the device.
#if __has_include(<UIKit/UIKit.h>)
#import <UIKit/UIKit.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#else
typedef unsigned long NSUInteger;
typedef long NSInteger;
typedef _Bool BOOL;
typedef double CGFloat;
typedef struct { double x, y; } CGPoint;
typedef struct { double width, height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;
typedef struct { double top, left, bottom, right; } UIEdgeInsets;

#define nil ((id)0)
@class NSString, UIApplication, UIScene, UISceneSession, UISceneConnectionOptions, UIWindowScene;
@protocol UIApplicationDelegate @end
@protocol UIWindowSceneDelegate @end
// Match Apple's root object layout. Clang can bake offsets directly into
// accessors of direct NSObject subclasses such as PSRenderTest.
__attribute__((objc_root_class))
@interface NSObject {
    @private Class isa;
}
+ (instancetype)alloc;
+ (instancetype)new;
+ (BOOL)respondsToSelector:(SEL)sel;
- (BOOL)respondsToSelector:(SEL)sel;
- (instancetype)copy;
+ (void)cancelPreviousPerformRequestsWithTarget:(id)target selector:(SEL)action object:(id)obj;
- (void)performSelector:(SEL)action withObject:(id)obj afterDelay:(double)seconds;
- (void)performSelectorInBackground:(SEL)action withObject:(id)obj;
- (void)performSelectorOnMainThread:(SEL)action withObject:(id)obj waitUntilDone:(BOOL)wait;
@end
extern Class NSClassFromString(NSString *aClassName);
@interface NSNotificationCenter : NSObject
+ (instancetype)defaultCenter;
- (void)addObserver:(id)observer selector:(SEL)aSelector name:(NSString *)aName object:(id)anObject;
- (void)removeObserver:(id)observer;
@end
@interface NSString : NSObject
+ (instancetype)stringWithString:(NSString *)source;
+ (instancetype)stringWithUTF8String:(const char *)bytes;
@property(readonly) NSUInteger length;
@property(readonly) const char *UTF8String;
@property(readonly) const char *fileSystemRepresentation;
- (NSString *)substringToIndex:(NSUInteger)index;
- (NSString *)stringByReplacingOccurrencesOfString:(NSString *)target withString:(NSString *)replacement;
+ (instancetype)stringWithFormat:(NSString *)format, ... __attribute__((format(__NSString__,1,2)));
@end
@interface NSMutableString : NSString
+ (instancetype)stringWithCapacity:(NSUInteger)n;
- (void)appendFormat:(NSString *)format, ... __attribute__((format(__NSString__,1,2)));
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)pathForResource:(NSString *)name ofType:(NSString *)type inDirectory:(NSString *)subpath;
@end
@interface NSError : NSObject
@property(readonly) NSString *localizedDescription;
@end
@interface NSData : NSObject @end
@interface NSNumber : NSObject
+ (instancetype)numberWithDouble:(double)value;
+ (instancetype)numberWithBool:(BOOL)value;
@property(readonly) long long longLongValue;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionaryWithObjects:(const id [])objects forKeys:(const id [])keys count:(NSUInteger)n;
- (id)objectForKeyedSubscript:(id)key;
@end
@interface NSAttributedString : NSObject
- (instancetype)initWithString:(NSString *)str attributes:(NSDictionary *)attrs;
@end
extern NSString *const NSFontAttributeName;
extern NSString *const NSForegroundColorAttributeName;
extern NSString *const NSKernAttributeName;
@interface NSArray : NSObject
+ (instancetype)arrayWithObjects:(const id [])objects count:(NSUInteger)count;
@property(readonly) NSUInteger count;
@property(readonly) id firstObject;
- (id)objectAtIndexedSubscript:(NSUInteger)i;
- (NSString *)componentsJoinedByString:(NSString *)separator;
@end
@interface NSException : NSObject
@property(readonly) NSString *name;
@property(readonly) NSString *reason;
@property(readonly) NSArray *callStackSymbols;
@end
extern void NSSetUncaughtExceptionHandler(void (*handler)(NSException *exception));
@interface NSUserDefaults : NSObject
- (NSString *)stringForKey:(NSString *)key;
+ (instancetype)standardUserDefaults;
- (NSData *)dataForKey:(NSString *)key;
- (id)objectForKey:(NSString *)key;
- (BOOL)boolForKey:(NSString *)key;
- (NSInteger)integerForKey:(NSString *)key;
- (void)setObject:(id)value forKey:(NSString *)key;
- (void)setBool:(BOOL)value forKey:(NSString *)key;
- (void)setInteger:(NSInteger)value forKey:(NSString *)key;
- (void)removeObjectForKey:(NSString *)key;
@end
enum { NSURLBookmarkCreationMinimalBookmark=1<<9, NSURLBookmarkResolutionWithoutUI=1<<8 };
@interface NSURL : NSObject
@property(readonly) BOOL isFileURL;
@property(readonly) const char *fileSystemRepresentation;
- (NSURL *)URLByAppendingPathComponent:(NSString *)name isDirectory:(BOOL)isDirectory;
- (BOOL)startAccessingSecurityScopedResource;
- (void)stopAccessingSecurityScopedResource;
- (NSData *)bookmarkDataWithOptions:(NSUInteger)options includingResourceValuesForKeys:(NSArray *)keys
                       relativeToURL:(NSURL *)url error:(NSError **)error;
+ (NSURL *)URLByResolvingBookmarkData:(NSData *)data options:(NSUInteger)options relativeToURL:(NSURL *)url
                  bookmarkDataIsStale:(BOOL *)stale error:(NSError **)error;
@end
@interface NSFileManager : NSObject
+ (instancetype)defaultManager;
- (NSURL *)URLForDirectory:(NSUInteger)directory inDomain:(NSUInteger)domain
         appropriateForURL:(NSURL *)url create:(BOOL)create error:(NSError **)error;
- (BOOL)fileExistsAtPath:(NSString *)path;
- (BOOL)createDirectoryAtURL:(NSURL *)url withIntermediateDirectories:(BOOL)parents
                  attributes:(id)attributes error:(NSError **)error;
- (BOOL)moveItemAtURL:(NSURL *)source toURL:(NSURL *)destination error:(NSError **)error;
- (BOOL)removeItemAtURL:(NSURL *)url error:(NSError **)error;
@end
enum { NSDocumentDirectory=9, NSApplicationSupportDirectory=14, NSUserDomainMask=1 };
@interface NSURL (PSInstallURL)
@property(readonly) NSString *path;
@property(readonly) NSURL *URLByDeletingLastPathComponent;
@property(readonly) NSURL *URLByResolvingSymlinksInPath;
@end
@interface UIApplication : NSObject
+ (instancetype)sharedApplication;
@property(getter=isIdleTimerDisabled) BOOL idleTimerDisabled;
@end
@interface NSFileCoordinator : NSObject
- (void)coordinateReadingItemAtURL:(NSURL *)url options:(NSUInteger)options error:(NSError **)error
                       byAccessor:(void (^)(NSURL *))accessor;
@end
@interface UTType : NSObject
+ (instancetype)typeWithIdentifier:(NSString *)identifier;
@end
@interface NSCondition : NSObject
- (void)lock;
- (void)unlock;
- (void)wait;
- (void)signal;
- (void)broadcast;
@end
@interface NSMutableData : NSData
+ (instancetype)dataWithLength:(NSUInteger)length;
@property(readonly) void *mutableBytes;
@end
@interface UIDevice : NSObject
+ (instancetype)currentDevice;
@property(readonly) NSString *systemVersion;
@end
@interface UIPasteboard : NSObject
@property(readonly) NSInteger changeCount;
- (void)setData:(NSData *)data forPasteboardType:(NSString *)type;
+ (instancetype)generalPasteboard;
@property(copy) NSString *string;
@end
extern void UIRectFill(CGRect rect);
typedef struct CGContext *CGContextRef;
extern CGContextRef UIGraphicsGetCurrentContext(void);
extern void CGContextSaveGState(CGContextRef);
extern void CGContextRestoreGState(CGContextRef);
typedef struct CGColorSpace *CGColorSpaceRef;
typedef struct CGGradient *CGGradientRef;
extern CGColorSpaceRef CGColorSpaceCreateDeviceRGB(void);
extern void CGColorSpaceRelease(CGColorSpaceRef);
extern CGGradientRef CGGradientCreateWithColorComponents(CGColorSpaceRef,const CGFloat *,const CGFloat *,NSUInteger);
extern void CGGradientRelease(CGGradientRef);
extern void CGContextDrawLinearGradient(CGContextRef,CGGradientRef,CGPoint,CGPoint,unsigned);
extern void CGContextDrawRadialGradient(CGContextRef,CGGradientRef,CGPoint,CGFloat,CGPoint,CGFloat,unsigned);
extern void CGContextSetRGBFillColor(CGContextRef,CGFloat,CGFloat,CGFloat,CGFloat);
extern void CGContextSetRGBStrokeColor(CGContextRef,CGFloat,CGFloat,CGFloat,CGFloat);
extern void CGContextSetLineWidth(CGContextRef,CGFloat);
extern void CGContextSetLineCap(CGContextRef,int);
extern void CGContextSetLineJoin(CGContextRef,int);
extern void CGContextFillRect(CGContextRef,CGRect);
extern void CGContextStrokeRect(CGContextRef,CGRect);
extern void CGContextFillEllipseInRect(CGContextRef,CGRect);
extern void CGContextClipToRect(CGContextRef,CGRect);
extern void CGContextMoveToPoint(CGContextRef,CGFloat,CGFloat);
extern void CGContextAddLineToPoint(CGContextRef,CGFloat,CGFloat);
extern void CGContextAddCurveToPoint(CGContextRef,CGFloat,CGFloat,CGFloat,CGFloat,CGFloat,CGFloat);
extern void CGContextAddQuadCurveToPoint(CGContextRef,CGFloat,CGFloat,CGFloat,CGFloat);
extern void CGContextAddArc(CGContextRef,CGFloat,CGFloat,CGFloat,CGFloat,CGFloat,int);
extern void CGContextClosePath(CGContextRef);
extern void CGContextFillPath(CGContextRef);
extern void CGContextStrokePath(CGContextRef);
extern void CGContextScaleCTM(CGContextRef,CGFloat,CGFloat);
extern void CGContextSetShouldAntialias(CGContextRef,_Bool);
@interface UIColor : NSObject
- (void)setFill;
+ (instancetype)colorWithRed:(CGFloat)r green:(CGFloat)g blue:(CGFloat)b alpha:(CGFloat)a;
+ (instancetype)clearColor;
+ (instancetype)labelColor;
+ (instancetype)secondaryLabelColor;
+ (instancetype)separatorColor;
+ (instancetype)systemBackgroundColor;
+ (instancetype)secondarySystemGroupedBackgroundColor;
- (UIColor *)colorWithAlphaComponent:(CGFloat)alpha;
@end
@interface UIFont : NSObject
+ (instancetype)systemFontOfSize:(CGFloat)size weight:(CGFloat)weight;
+ (instancetype)monospacedSystemFontOfSize:(CGFloat)size weight:(CGFloat)weight;
+ (instancetype)fontWithName:(NSString *)fontName size:(CGFloat)fontSize;
@end
@interface UIImage : NSObject
+ (instancetype)systemImageNamed:(NSString *)name;
@end
@interface CALayer : NSObject
@property CGFloat cornerRadius;
@property CGFloat borderWidth;
@end
@class UIWindow, UIWindowScene;
@interface UIScreen : NSObject
@property(readonly) CGRect nativeBounds;
@property(readonly) NSInteger maximumFramesPerSecond;
@end
@interface UIWindowScene : NSObject
@property(readonly) UIScreen *screen;
- (void)requestGeometryUpdateWithPreferences:(id)geometryPreferences
                                errorHandler:(void (^)(NSError *error))errorHandler;
@end
@interface UIResponder : NSObject @end
@interface UIView : UIResponder
- (instancetype)initWithFrame:(CGRect)frame;
@property CGRect frame;
@property(readonly) CGRect bounds;
@property(readonly) UIEdgeInsets safeAreaInsets;
@property(readonly) CALayer *layer;
@property NSInteger contentMode;
@property(copy) NSString *accessibilityLabel;
@property(readonly) UIWindow *window;
@property(strong) UIColor *backgroundColor;
@property(strong) UIColor *tintColor;
@property CGFloat alpha;
@property BOOL clipsToBounds;
@property(nonatomic, getter=isOpaque) BOOL opaque;
@property(nonatomic, getter=isHidden) BOOL hidden;
@property(nonatomic, getter=isMultipleTouchEnabled) BOOL multipleTouchEnabled;
@property(nonatomic, getter=isUserInteractionEnabled) BOOL userInteractionEnabled;
@property(strong) id cornerConfiguration;
- (void)addSubview:(UIView *)view;
- (void)insertSubview:(UIView *)view atIndex:(NSInteger)index;
- (void)removeFromSuperview;
- (void)setNeedsDisplay;
- (void)setNeedsLayout;
- (void)layoutSubviews;
- (void)drawRect:(CGRect)rect;
- (UIView *)hitTest:(CGPoint)point withEvent:(id)event;
@end
@interface UIImageView : UIView
- (instancetype)initWithImage:(UIImage *)image;
@property(strong) UIImage *image;
@end
@interface UIActivityIndicatorView : UIView
- (instancetype)initWithActivityIndicatorStyle:(NSInteger)style;
@property(strong) UIColor *color;
- (void)startAnimating;
- (void)stopAnimating;
@end
@interface UIVisualEffect : NSObject @end
@interface UIBlurEffect : UIVisualEffect
+ (instancetype)effectWithStyle:(NSInteger)style;
@end
@interface UIVisualEffectView : UIView
- (instancetype)initWithEffect:(UIVisualEffect *)effect;
@property(readonly) UIView *contentView;
@property(copy) UIVisualEffect *effect;
@end
@interface UIScrollView : UIView
@property CGSize contentSize;
@property UIEdgeInsets contentInset;
@property BOOL showsVerticalScrollIndicator;
@property BOOL alwaysBounceVertical;
@end
@interface UITextView : UIScrollView
@property(copy) NSString *text;
@property(strong) UIFont *font;
@property(strong) UIColor *textColor;
@property(nonatomic,getter=isEditable) BOOL editable;
@property(nonatomic,getter=isSelectable) BOOL selectable;
@end
@interface UILabel : UIView
@property(copy) NSString *text;
@property(copy) NSAttributedString *attributedText;
@property(strong) UIFont *font;
@property(strong) UIColor *textColor;
@property(strong) UIColor *shadowColor;
@property CGSize shadowOffset;
@property NSInteger numberOfLines;
@property NSInteger textAlignment;
@property BOOL adjustsFontSizeToFitWidth;
@property CGFloat minimumScaleFactor;
@end
@interface UITouch : NSObject
- (CGPoint)locationInView:(UIView *)view;
@end
@interface UIControl : UIView
- (void)addTarget:(id)target action:(SEL)action forControlEvents:(NSUInteger)events;
- (void)sendActionsForControlEvents:(NSUInteger)controlEvents;
- (BOOL)beginTrackingWithTouch:(UITouch *)touch withEvent:(id)event;
- (BOOL)continueTrackingWithTouch:(UITouch *)touch withEvent:(id)event;
- (void)endTrackingWithTouch:(UITouch *)touch withEvent:(id)event;
- (void)cancelTrackingWithEvent:(id)event;
@property(nonatomic, getter=isEnabled) BOOL enabled;
@property(nonatomic, getter=isHighlighted) BOOL highlighted;
@property(nonatomic, getter=isSelected) BOOL selected;
@end
@interface UIButtonConfiguration : NSObject
+ (instancetype)plainButtonConfiguration;
+ (instancetype)grayButtonConfiguration;
+ (instancetype)tintedButtonConfiguration;
+ (instancetype)filledButtonConfiguration;
+ (instancetype)glassButtonConfiguration;
+ (instancetype)prominentGlassButtonConfiguration;
+ (instancetype)clearGlassButtonConfiguration;
+ (instancetype)prominentClearGlassButtonConfiguration;
@property(copy) NSString *title;
@property(copy) NSString *subtitle;
@property(strong) UIImage *image;
@property(strong) UIColor *baseForegroundColor;
@property(strong) UIColor *baseBackgroundColor;
@property NSInteger cornerStyle;
@property NSInteger buttonSize;
@property CGFloat imagePadding;
@end
@interface UIButton : UIControl
+ (instancetype)buttonWithType:(NSInteger)type;
+ (instancetype)buttonWithConfiguration:(UIButtonConfiguration *)configuration primaryAction:(id)primaryAction;
@property(copy) UIButtonConfiguration *configuration;
@property(readonly) UILabel *titleLabel;
- (void)setTitle:(NSString *)title forState:(NSUInteger)state;
- (void)setTitleColor:(UIColor *)color forState:(NSUInteger)state;
- (void)setImage:(UIImage *)image forState:(NSUInteger)state;
@end
@interface UISwitch : UIControl
@property(nonatomic, getter=isOn) BOOL on;
@property(strong) UIColor *onTintColor;
@end
@interface UISegmentedControl : UIControl
- (instancetype)initWithItems:(NSArray *)items;
- (void)setEnabled:(BOOL)enabled forSegmentAtIndex:(NSUInteger)index;
@property NSInteger selectedSegmentIndex;
@property(strong) UIColor *selectedSegmentTintColor;
@end
@interface UIImpactFeedbackGenerator : NSObject
- (instancetype)initWithStyle:(NSInteger)style;
- (void)prepare;
- (void)impactOccurred;
@end
@interface UIBarButtonItem : NSObject
- (instancetype)initWithImage:(UIImage *)image style:(NSInteger)style target:(id)target action:(SEL)action;
- (instancetype)initWithTitle:(NSString *)title style:(NSInteger)style target:(id)target action:(SEL)action;
- (instancetype)initWithBarButtonSystemItem:(NSInteger)systemItem target:(id)target action:(SEL)action;
@property(strong) UIColor *tintColor;
@end
@interface UINavigationItem : NSObject
@property(copy) NSString *title;
@property(strong) UIBarButtonItem *leftBarButtonItem;
@property(strong) UIBarButtonItem *rightBarButtonItem;
@property(copy) NSArray *rightBarButtonItems;
@end
@interface UISheetPresentationControllerDetent : NSObject
+ (instancetype)mediumDetent;
+ (instancetype)largeDetent;
@end
@interface UISheetPresentationController : NSObject
@property(copy) NSArray *detents;
@property BOOL prefersGrabberVisible;
@property BOOL prefersScrollingExpandsWhenScrolledToEdge;
@end
@interface UIViewController : UIResponder
@property(strong) UIView *view;
@property(readonly) UINavigationItem *navigationItem;
@property(readonly) UISheetPresentationController *sheetPresentationController;
@property NSInteger modalPresentationStyle;
- (void)viewDidLoad;
- (void)viewDidLayoutSubviews;
- (void)viewDidAppear:(BOOL)animated;
- (void)presentViewController:(UIViewController *)controller animated:(BOOL)animated completion:(void (^)(void))completion;
- (void)setNeedsUpdateOfSupportedInterfaceOrientations;
- (void)setNeedsStatusBarAppearanceUpdate;
- (void)setNeedsUpdateOfHomeIndicatorAutoHidden;
- (void)setNeedsUpdateOfScreenEdgesDeferringSystemGestures;
- (NSUInteger)supportedInterfaceOrientations;
- (BOOL)prefersStatusBarHidden;
- (BOOL)prefersHomeIndicatorAutoHidden;
- (NSUInteger)preferredScreenEdgesDeferringSystemGestures;
@end
@interface UINavigationBarAppearance : NSObject
- (void)configureWithOpaqueBackground;
@property(copy) UIColor *backgroundColor;
@property(copy) UIColor *shadowColor;
@property(copy) NSDictionary *titleTextAttributes;
@end
@interface UINavigationBar : UIView
@property(copy) UINavigationBarAppearance *standardAppearance;
@property(copy) UINavigationBarAppearance *scrollEdgeAppearance;
@property(copy) UINavigationBarAppearance *compactAppearance;
@end
@interface UINavigationController : UIViewController
- (instancetype)initWithRootViewController:(UIViewController *)rootViewController;
@property(readonly) UINavigationBar *navigationBar;
@end
@interface UIActivityViewController : UIViewController
- (instancetype)initWithActivityItems:(NSArray *)items applicationActivities:(NSArray *)activities;
@end
@protocol UIDocumentPickerDelegate @end
@interface UIDocumentPickerViewController : UIViewController
- (instancetype)initForOpeningContentTypes:(NSArray *)types asCopy:(BOOL)copy;
@property(weak) id<UIDocumentPickerDelegate> delegate;
@end
@interface UIWindow : UIView
- (instancetype)initWithWindowScene:(UIWindowScene *)scene;
@property(readonly) UIWindowScene *windowScene;
@property(strong) UIViewController *rootViewController;
- (void)makeKeyAndVisible;
@end
extern int UIApplicationMain(int, char **, NSString *, NSString *);
enum {
    UIControlEventValueChanged = 1 << 12,
    UIControlEventTouchUpInside = 1 << 6,
    UIButtonTypeSystem = 1,
    NSTextAlignmentCenter = 1,
    NSTextAlignmentRight = 2,
    UIViewContentModeScaleAspectFit = 1,
    UIInterfaceOrientationMaskPortrait = 1 << 1,
    UIInterfaceOrientationMaskLandscapeRight = 1 << 3,
    UIInterfaceOrientationMaskLandscapeLeft = 1 << 4,
    UIInterfaceOrientationMaskLandscape = (1 << 3) | (1 << 4),
    UIInterfaceOrientationMaskAllButUpsideDown = (1 << 1) | (1 << 3) | (1 << 4),
    UIRectEdgeNone = 0,
    UIRectEdgeAll = 15,
};

typedef struct { NSUInteger x,y,z; } MTLOrigin;
typedef struct { NSUInteger width,height,depth; } MTLSize;
typedef struct { MTLOrigin origin; MTLSize size; } MTLRegion;
typedef struct { double red, green, blue, alpha; } MTLClearColor;
enum { MTLPixelFormatRGBA8Unorm=70, MTLTextureUsageRenderTarget=4,
       MTLStorageModeShared=0, MTLLoadActionDontCare=0, MTLLoadActionClear=2, MTLStoreActionStore=1,
       MTLCommandBufferStatusCompleted=4, MTLPrimitiveTypeTriangle=3 };
@protocol MTLTexture
@property(readonly) NSUInteger width;
@property(readonly) NSUInteger height;
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level withBytes:(const void *)pixels
          bytesPerRow:(NSUInteger)pitch;
- (void)getBytes:(void *)out bytesPerRow:(NSUInteger)pitch fromRegion:(MTLRegion)region
     mipmapLevel:(NSUInteger)level;
@end
@interface MTLTextureDescriptor : NSObject
+ (instancetype)texture2DDescriptorWithPixelFormat:(NSUInteger)format width:(NSUInteger)width
                                           height:(NSUInteger)height mipmapped:(BOOL)mipmapped;
@property NSUInteger usage;
@property NSUInteger storageMode;
@end
@interface MTLRenderPassColorAttachmentDescriptor : NSObject
@property(strong) id<MTLTexture> texture;
@property NSUInteger loadAction;
@property NSUInteger storeAction;
@property MTLClearColor clearColor;
@end
@interface MTLRenderPassColorAttachmentDescriptorArray : NSObject
- (MTLRenderPassColorAttachmentDescriptor *)objectAtIndexedSubscript:(NSUInteger)index;
@end
@interface MTLRenderPassDepthAttachmentDescriptor : NSObject
@property(strong) id<MTLTexture> texture;
@property NSUInteger loadAction;
@property NSUInteger storeAction;
@property double clearDepth;
@end
@interface MTLRenderPassDescriptor : NSObject
+ (instancetype)renderPassDescriptor;
@property(readonly) MTLRenderPassColorAttachmentDescriptorArray *colorAttachments;
@property(readonly) MTLRenderPassDepthAttachmentDescriptor *depthAttachment;
@end
@protocol MTLFunction @end
@protocol MTLLibrary
- (id<MTLFunction>)newFunctionWithName:(NSString *)name;
@end
@protocol MTLRenderPipelineState @end
@interface MTLRenderPipelineColorAttachmentDescriptor : NSObject
@property NSUInteger pixelFormat;
@end
@interface MTLRenderPipelineColorAttachmentDescriptorArray : NSObject
- (MTLRenderPipelineColorAttachmentDescriptor *)objectAtIndexedSubscript:(NSUInteger)index;
@end
@interface MTLRenderPipelineDescriptor : NSObject
@property NSUInteger depthAttachmentPixelFormat;
@property(strong) id<MTLFunction> vertexFunction;
@property(strong) id<MTLFunction> fragmentFunction;
@property(readonly) MTLRenderPipelineColorAttachmentDescriptorArray *colorAttachments;
@end
enum { MTLPixelFormatDepth32Float=252, MTLTextureUsageShaderRead=1, MTLStorageModePrivate=2,
       MTLCompareFunctionLess=1, MTLIndexTypeUInt16=0, MTLStoreActionDontCare=0,
       MTLResourceStorageModeShared=0 };
@protocol MTLBuffer
@property(readonly) NSUInteger length;
- (void *)contents;
@end
@protocol MTLDepthStencilState @end
@interface MTLDepthStencilDescriptor : NSObject
@property NSUInteger depthCompareFunction;
@property(nonatomic, getter=isDepthWriteEnabled) BOOL depthWriteEnabled;
@end
@protocol MTLRenderCommandEncoder
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setDepthStencilState:(id<MTLDepthStencilState>)state;
- (void)setFragmentTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index;
- (void)drawIndexedPrimitives:(NSUInteger)type indexCount:(NSUInteger)count indexType:(NSUInteger)indexType
                  indexBuffer:(id<MTLBuffer>)indices indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances baseVertex:(NSInteger)base baseInstance:(NSUInteger)first;
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)state;
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)drawPrimitives:(NSUInteger)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count;
- (void)endEncoding;
@end
@protocol MTLDrawable
@property(readonly) double presentedTime;
- (void)addPresentedHandler:(void (^)(id<MTLDrawable>))handler;
@end
@protocol CAMetalDrawable <MTLDrawable>
@property(readonly) id<MTLTexture> texture;
@end
@protocol MTLCommandBuffer
@property(readonly) double GPUStartTime;
@property(readonly) double GPUEndTime;
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)desc;
- (void)commit;
- (void)presentDrawable:(id<MTLDrawable>)drawable;
- (void)addCompletedHandler:(void (^)(id<MTLCommandBuffer>))handler;
- (void)waitUntilScheduled;
- (void)waitUntilCompleted;
@property(readonly) NSUInteger status;
@property(readonly) NSError *error;
@end
@protocol MTLCommandQueue
- (id<MTLCommandBuffer>)commandBuffer;
@end
@protocol MTLDevice
@property(readonly) NSUInteger currentAllocatedSize;
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(NSUInteger)options;
- (id<MTLBuffer>)newBufferWithBytes:(const void *)data length:(NSUInteger)length options:(NSUInteger)options;
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)desc;
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(id)options error:(NSError **)error;
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc
                                                          error:(NSError **)error;
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc;
@property(readonly) NSString *name;
@end
extern id<MTLDevice> MTLCreateSystemDefaultDevice(void) __attribute__((ns_returns_retained));
extern double CACurrentMediaTime(void);
enum { MTLPixelFormatBGRA8Unorm=80, MTLCommandBufferStatusError=5 };
@class MTKView;
@protocol MTKViewDelegate
- (void)drawInMTKView:(MTKView *)view;
- (void)mtkView:(MTKView *)view drawableSizeWillChange:(CGSize)size;
@end
@interface MTKView : UIView
- (void)draw;
- (instancetype)initWithFrame:(CGRect)frame device:(id<MTLDevice>)device;
@property(weak) id<MTKViewDelegate> delegate;
@property(getter=isPaused) BOOL paused;
@property BOOL autoResizeDrawable;
@property BOOL framebufferOnly;
@property NSInteger preferredFramesPerSecond;
@property NSUInteger colorPixelFormat;
@property NSUInteger depthStencilPixelFormat;
@property double clearDepth;
@property(readonly) CGSize drawableSize;
@property(readonly) MTLRenderPassDescriptor *currentRenderPassDescriptor;
@property(readonly) id<CAMetalDrawable> currentDrawable;
@end
#endif
