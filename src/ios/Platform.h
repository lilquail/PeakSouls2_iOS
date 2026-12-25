#pragma once
#include <stdint.h>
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
#import <MetalFX/MetalFX.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <fcntl.h>
#include <unistd.h>
#else
typedef unsigned long NSUInteger;
typedef long NSInteger;
typedef _Bool BOOL;
typedef double CGFloat;
typedef struct { double x, y; } CGPoint;
typedef struct { double width, height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;
typedef struct { double top, left, bottom, right; } UIEdgeInsets;
typedef struct { NSUInteger location, length; } NSRange;

extern int open(const char *, int, ...), close(int);
extern long read(int, void *, unsigned long), write(int, const void *, unsigned long);
extern long pread(int, void *, unsigned long, long long), pwrite(int, const void *, unsigned long, long long);
extern long long lseek(int, long long, int);
extern void arc4random_buf(void *, unsigned long);
extern char *strstr(const char *, const char *);
enum { O_RDONLY=0, O_WRONLY=1, O_NONBLOCK=4, O_APPEND=0x0008, O_NOFOLLOW=0x0100, O_CREAT=0x0200, SEEK_SET=0, SEEK_END=2 };

#define nil ((id)0)
@class NSString, UIApplication, UIScene, UISceneSession, UISceneConnectionOptions, UIWindowScene;
@protocol UIApplicationDelegate @end
@protocol UIWindowSceneDelegate @end
// Match Apple's root object layout so direct NSObject subclasses get valid ivar offsets.
__attribute__((objc_root_class))
@interface NSObject {
    @private Class isa;
}
+ (instancetype)alloc;
+ (instancetype)new;
+ (Class)class;
- (instancetype)init;
- (BOOL)isEqual:(id)obj;
- (BOOL)isKindOfClass:(Class)cls;
+ (BOOL)respondsToSelector:(SEL)sel;
- (BOOL)respondsToSelector:(SEL)sel;
- (instancetype)copy;
+ (void)cancelPreviousPerformRequestsWithTarget:(id)obj;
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
@class NSData, NSError;
@interface NSString : NSObject
+ (instancetype)stringWithString:(NSString *)source;
+ (instancetype)stringWithUTF8String:(const char *)bytes;
- (instancetype)initWithData:(NSData *)data encoding:(NSUInteger)encoding;
- (instancetype)initWithBytes:(const void *)bytes length:(NSUInteger)len encoding:(NSUInteger)encoding;
@property(readonly) NSUInteger length;
@property(readonly) const char *UTF8String;
@property(readonly) const char *fileSystemRepresentation;
@property(readonly) NSString *uppercaseString;
- (BOOL)getCString:(char *)buffer maxLength:(NSUInteger)size encoding:(NSUInteger)encoding;
- (NSUInteger)lengthOfBytesUsingEncoding:(NSUInteger)encoding;
- (BOOL)hasSuffix:(NSString *)suffix;
- (NSData *)dataUsingEncoding:(NSUInteger)encoding;
- (BOOL)isEqualToString:(NSString *)s;
- (NSInteger)caseInsensitiveCompare:(NSString *)s;
- (NSString *)substringToIndex:(NSUInteger)index;
- (NSString *)stringByReplacingOccurrencesOfString:(NSString *)target withString:(NSString *)replacement;
+ (instancetype)stringWithFormat:(NSString *)format, ... __attribute__((format(__NSString__,1,2)));
@end
@interface NSMutableString : NSString
+ (instancetype)stringWithCapacity:(NSUInteger)n;
- (void)appendString:(NSString *)aString;
- (void)appendFormat:(NSString *)format, ... __attribute__((format(__NSString__,1,2)));
@end
@interface NSError : NSObject
@property(readonly) NSInteger code;
@property(readonly) NSString *domain;
@property(readonly) NSString *localizedDescription;
@end
@class NSURL;
@interface NSData : NSObject
@property(readonly) NSUInteger length;
@property(readonly) const void *bytes;
+ (instancetype)dataWithBytes:(const void *)p length:(NSUInteger)n;
- (NSData *)base64EncodedDataWithOptions:(NSUInteger)options;
- (instancetype)initWithBase64EncodedData:(NSData *)data options:(NSUInteger)options;
- (BOOL)writeToURL:(NSURL *)url options:(NSUInteger)options error:(NSError **)error;
@end
@interface NSProcessInfo : NSObject
+ (instancetype)processInfo;
@property(readonly) NSInteger thermalState;
@property(readonly) NSUInteger activeProcessorCount;
@end
enum { NSOperationQueuePriorityVeryHigh = 8 };
@interface NSOperation : NSObject
@property NSInteger queuePriority;
- (BOOL)isFinished;
- (BOOL)isCancelled;
- (void)waitUntilFinished;
- (void)main;
@end
@interface NSOperationQueue : NSObject
+ (instancetype)mainQueue;
@property NSInteger maxConcurrentOperationCount;
@property NSInteger qualityOfService;
@property(getter=isSuspended) BOOL suspended;
- (void)addOperation:(NSOperation *)op;
- (void)addOperationWithBlock:(void (^)(void))block;
- (void)cancelAllOperations;
- (void)waitUntilAllOperationsAreFinished;
@end
@interface NSThread : NSObject
- (instancetype)initWithTarget:(id)target selector:(SEL)action object:(id)object;
@property NSUInteger stackSize;
@property NSInteger qualityOfService;
- (void)start;
@end
extern NSString *const UIApplicationUserDidTakeScreenshotNotification;
extern NSString *const UIApplicationDidReceiveMemoryWarningNotification;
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
- (void)appendBytes:(const void *)bytes length:(NSUInteger)length;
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
extern void CGContextAddQuadCurveToPoint(CGContextRef,CGFloat,CGFloat,CGFloat,CGFloat);
extern void CGContextAddArc(CGContextRef,CGFloat,CGFloat,CGFloat,CGFloat,CGFloat,int);
extern void CGContextClosePath(CGContextRef);
extern void CGContextFillPath(CGContextRef);
extern void CGContextStrokePath(CGContextRef);
extern void CGContextScaleCTM(CGContextRef,CGFloat,CGFloat);
extern void CGContextSetShouldAntialias(CGContextRef,_Bool);
@interface UIColor : NSObject
+ (instancetype)colorWithRed:(CGFloat)r green:(CGFloat)g blue:(CGFloat)b alpha:(CGFloat)a;
+ (instancetype)clearColor;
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
@end
@class UIWindow, UIWindowScene;
@interface UIScreen : NSObject
@property(readonly) CGRect nativeBounds;
@end
@interface UIWindowScene : NSObject
@property(readonly) UIScreen *screen;
- (void)requestGeometryUpdateWithPreferences:(id)geometryPreferences
                                errorHandler:(void (^)(NSError *error))errorHandler;
@end
@interface UIResponder : NSObject @end
@interface UIView : UIResponder
+ (Class)layerClass;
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
@interface UIActivityIndicatorView : UIView
- (instancetype)initWithActivityIndicatorStyle:(NSInteger)style;
@property(strong) UIColor *color;
- (void)startAnimating;
- (void)stopAnimating;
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
@interface UISlider : UIControl
@property float minimumValue;
@property float maximumValue;
@property float value;
@property(strong) UIColor *minimumTrackTintColor;
@property(strong) UIColor *maximumTrackTintColor;
@end
@interface UIButtonConfiguration : NSObject
+ (instancetype)filledButtonConfiguration;
@property(copy) NSString *title;
@property(strong) UIImage *image;
@property(strong) UIColor *baseForegroundColor;
@property(strong) UIColor *baseBackgroundColor;
@property NSInteger cornerStyle;
@property CGFloat imagePadding;
@end
@interface UIButton : UIControl
+ (instancetype)buttonWithConfiguration:(UIButtonConfiguration *)configuration primaryAction:(id)primaryAction;
@property(copy) UIButtonConfiguration *configuration;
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
@property(readonly) UIViewController *presentedViewController;
@property NSInteger modalPresentationStyle;
- (void)viewDidLoad;
- (void)viewDidLayoutSubviews;
- (void)viewDidAppear:(BOOL)animated;
- (void)presentViewController:(UIViewController *)controller animated:(BOOL)animated completion:(void (^)(void))completion;
- (void)dismissViewControllerAnimated:(BOOL)animated completion:(void (^)(void))block;
- (void)setNeedsUpdateOfSupportedInterfaceOrientations;
- (void)setNeedsStatusBarAppearanceUpdate;
- (void)setNeedsUpdateOfHomeIndicatorAutoHidden;
- (void)setNeedsUpdateOfScreenEdgesDeferringSystemGestures;
- (NSUInteger)supportedInterfaceOrientations;
- (BOOL)prefersStatusBarHidden;
- (BOOL)prefersHomeIndicatorAutoHidden;
- (NSUInteger)preferredScreenEdgesDeferringSystemGestures;
@end
@interface UITextField : UIView
@property(copy) NSString *text, *placeholder;
@property BOOL secureTextEntry;
@property NSInteger autocapitalizationType, autocorrectionType, spellCheckingType;
@end
@interface UIAlertAction : NSObject
+ (instancetype)actionWithTitle:(NSString *)title style:(NSInteger)style handler:(void (^)(UIAlertAction *))block;
@end
@interface UIAlertController : UIViewController
+ (instancetype)alertControllerWithTitle:(NSString *)title message:(NSString *)message preferredStyle:(NSInteger)style;
@property(readonly) NSArray *textFields;
- (void)addAction:(UIAlertAction *)action;
- (void)addTextFieldWithConfigurationHandler:(void (^)(UITextField *))block;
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
    NSTextAlignmentCenter = 1,
    NSTextAlignmentRight = 2,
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
typedef struct { double originX, originY, width, height, znear, zfar; } MTLViewport;
typedef struct { NSUInteger x, y, width, height; } MTLScissorRect;
enum {
    MTLPixelFormatA8Unorm                = 1,
    MTLPixelFormatR8Unorm                = 10,
    MTLPixelFormatR16Unorm               = 20,
    MTLPixelFormatR16Float               = 25,
    MTLPixelFormatR32Float               = 55,
    MTLPixelFormatRG16Unorm              = 60,
    MTLPixelFormatRG16Float              = 65,
    MTLPixelFormatRGBA8Unorm             = 70,
    MTLPixelFormatRGBA8Unorm_sRGB        = 71,
    MTLPixelFormatBGRA8Unorm             = 80,
    MTLPixelFormatBGRA8Unorm_sRGB        = 81,
    MTLPixelFormatRGB10A2Unorm           = 90,
    MTLPixelFormatRG11B10Float           = 92,
    MTLPixelFormatRGBA16Unorm            = 110,
    MTLPixelFormatRGBA16Float            = 115,
    MTLPixelFormatRGBA32Float            = 125,
    MTLPixelFormatBC1_RGBA               = 130,
    MTLPixelFormatBC1_RGBA_sRGB          = 131,
    MTLPixelFormatBC2_RGBA               = 132,
    MTLPixelFormatBC2_RGBA_sRGB          = 133,
    MTLPixelFormatBC3_RGBA               = 134,
    MTLPixelFormatBC3_RGBA_sRGB          = 135,
    MTLPixelFormatDepth16Unorm           = 250,
    MTLPixelFormatDepth32Float           = 252,
    MTLPixelFormatDepth32Float_Stencil8  = 260,

    MTLTextureType1D                     = 0,
    MTLTextureType1DArray                = 1,
    MTLTextureType2D                     = 2,
    MTLTextureType2DArray                = 3,
    MTLTextureTypeCube                   = 5,
    MTLTextureType3D                     = 7,

    MTLTextureUsageShaderRead            = 1,
    MTLTextureUsageShaderWrite           = 2,
    MTLTextureUsageRenderTarget          = 4,
    MTLTextureUsagePixelFormatView       = 16,
    MTLStorageModeShared                 = 0,
    MTLStorageModePrivate                = 2,
    MTLResourceStorageModeShared         = 0,
    MTLLoadActionDontCare                = 0,
    MTLLoadActionLoad                    = 1,
    MTLLoadActionClear                   = 2,
    MTLStoreActionDontCare               = 0,
    MTLStoreActionStore                  = 1,
    MTLStoreActionUnknown                = 4,
    MTLCommandBufferStatusCompleted      = 4,
    MTLCommandBufferStatusError          = 5,
    MTLPrimitiveTypeTriangle             = 3,
    MTLCompareFunctionLess               = 1,
    MTLIndexTypeUInt16                   = 0,
    MTLIndexTypeUInt32                   = 1,
    MTLCullModeNone                      = 0,
    MTLCullModeFront                     = 1,
    MTLCullModeBack                      = 2,
    MTLWindingClockwise                  = 0,
    MTLWindingCounterClockwise           = 1,
    MTLTriangleFillModeFill              = 0,
    MTLTriangleFillModeLines             = 1,
    MTLDepthClipModeClip                 = 0,
    MTLDepthClipModeClamp                = 1,
    MTLPipelineOptionFailOnBinaryArchiveMiss = 4,

    MTLVertexFormatUChar4                = 3,
    MTLVertexFormatUChar4Normalized      = 9,
    MTLVertexFormatShort2                = 16,
    MTLVertexFormatShort4                = 18,
    MTLVertexFormatShort2Normalized      = 22,
    MTLVertexFormatShort4Normalized      = 24,
    MTLVertexFormatHalf2                 = 25,
    MTLVertexFormatHalf4                 = 27,
    MTLVertexFormatFloat                 = 28,
    MTLVertexFormatFloat2                = 29,
    MTLVertexFormatFloat3                = 30,
    MTLVertexFormatFloat4                = 31,

    MTLSamplerMinMagFilterNearest        = 0,
    MTLSamplerMinMagFilterLinear         = 1,
    MTLSamplerMipFilterNotMipmapped      = 0,
    MTLSamplerMipFilterNearest           = 1,
    MTLSamplerMipFilterLinear            = 2,
    MTLSamplerAddressModeClampToEdge     = 0,
    MTLSamplerAddressModeRepeat          = 2,
    MTLSamplerAddressModeMirrorRepeat    = 3,
    MTLSamplerAddressModeClampToBorderColor = 5,
    MTLVisibilityResultModeDisabled      = 0,
    MTLVisibilityResultModeCounting      = 2,
};
@protocol MTLTexture
@property(readonly) NSUInteger textureType;
@property(readonly) NSUInteger pixelFormat;
@property(readonly) NSUInteger width;
@property(readonly) NSUInteger height;
@property(readonly) NSUInteger depth;
@property(readonly) NSUInteger mipmapLevelCount;
@property(readonly) NSUInteger arrayLength;
- (id<MTLTexture>)newTextureViewWithPixelFormat:(NSUInteger)fmt textureType:(NSUInteger)type
                                         levels:(NSRange)levels slices:(NSRange)slices;
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level withBytes:(const void *)pixels
          bytesPerRow:(NSUInteger)pitch;
- (void)replaceRegion:(MTLRegion)region mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice
            withBytes:(const void *)bytes bytesPerRow:(NSUInteger)bpr bytesPerImage:(NSUInteger)bpi;
- (void)getBytes:(void *)out bytesPerRow:(NSUInteger)pitch fromRegion:(MTLRegion)region
     mipmapLevel:(NSUInteger)level;
@end
@interface MTLTextureDescriptor : NSObject
+ (instancetype)texture2DDescriptorWithPixelFormat:(NSUInteger)format width:(NSUInteger)width
                                           height:(NSUInteger)height mipmapped:(BOOL)mipmapped;
@property NSUInteger textureType;
@property NSUInteger pixelFormat;
@property NSUInteger width;
@property NSUInteger height;
@property NSUInteger depth;
@property NSUInteger mipmapLevelCount;
@property NSUInteger arrayLength;
@property NSUInteger usage;
@property NSUInteger storageMode;
@end
@protocol MTLBuffer
@property(readonly) NSUInteger length;
- (void *)contents;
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
@interface MTLRenderPassStencilAttachmentDescriptor : NSObject
@property(strong) id<MTLTexture> texture;
@property NSUInteger loadAction;
@property NSUInteger storeAction;
@property uint32_t clearStencil;
@end
@interface MTLRenderPassDescriptor : NSObject
+ (instancetype)renderPassDescriptor;
@property(readonly) MTLRenderPassColorAttachmentDescriptorArray *colorAttachments;
@property(readonly) MTLRenderPassDepthAttachmentDescriptor *depthAttachment;
@property(readonly) MTLRenderPassStencilAttachmentDescriptor *stencilAttachment;
@property(strong) id<MTLBuffer> visibilityResultBuffer;
@end
@protocol MTLFunction @end
@protocol MTLLibrary
- (id<MTLFunction>)newFunctionWithName:(NSString *)name;
@end
@protocol MTLRenderPipelineState @end
@protocol MTLComputePipelineState
@property(readonly) NSUInteger maxTotalThreadsPerThreadgroup;
@property(readonly) NSUInteger threadExecutionWidth;
@end
@protocol MTLComputeCommandEncoder
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state;
- (void)setTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index;
- (void)setBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)dispatchThreads:(MTLSize)threadsPerGrid threadsPerThreadgroup:(MTLSize)threadsPerThreadgroup;
- (void)endEncoding;
@end
@interface MTLVertexAttributeDescriptor : NSObject
@property NSUInteger format;
@property NSUInteger offset;
@property NSUInteger bufferIndex;
@end
@interface MTLVertexAttributeDescriptorArray : NSObject
- (MTLVertexAttributeDescriptor *)objectAtIndexedSubscript:(NSUInteger)index;
@end
@interface MTLVertexBufferLayoutDescriptor : NSObject
@property NSUInteger stride;
@property NSUInteger stepFunction;
@property NSUInteger stepRate;
@end
@interface MTLVertexBufferLayoutDescriptorArray : NSObject
- (MTLVertexBufferLayoutDescriptor *)objectAtIndexedSubscript:(NSUInteger)index;
@end
@interface MTLVertexDescriptor : NSObject
+ (instancetype)vertexDescriptor;
@property(readonly) MTLVertexAttributeDescriptorArray *attributes;
@property(readonly) MTLVertexBufferLayoutDescriptorArray *layouts;
@end
@interface MTLRenderPipelineColorAttachmentDescriptor : NSObject
@property NSUInteger pixelFormat;
@property(nonatomic, getter=isBlendingEnabled) BOOL blendingEnabled;
@property NSUInteger sourceRGBBlendFactor;
@property NSUInteger destinationRGBBlendFactor;
@property NSUInteger rgbBlendOperation;
@property NSUInteger sourceAlphaBlendFactor;
@property NSUInteger destinationAlphaBlendFactor;
@property NSUInteger alphaBlendOperation;
@property NSUInteger writeMask;
@end
@interface MTLRenderPipelineColorAttachmentDescriptorArray : NSObject
- (MTLRenderPipelineColorAttachmentDescriptor *)objectAtIndexedSubscript:(NSUInteger)index;
@end
@interface MTLRenderPipelineDescriptor : NSObject
@property NSUInteger depthAttachmentPixelFormat;
@property NSUInteger stencilAttachmentPixelFormat;
@property(getter=isAlphaToCoverageEnabled) BOOL alphaToCoverageEnabled;
@property(strong) id<MTLFunction> vertexFunction;
@property(strong) id<MTLFunction> fragmentFunction;
@property(copy) MTLVertexDescriptor *vertexDescriptor;
@property(copy) NSArray *binaryArchives;
@property(readonly) MTLRenderPipelineColorAttachmentDescriptorArray *colorAttachments;
@end
@interface MTLBinaryArchiveDescriptor : NSObject
@property(copy) NSURL *url;
@end
@interface MTLCompileOptions : NSObject
@property NSInteger optimizationLevel;
@property NSInteger mathMode;
@end
@protocol MTLBinaryArchive
- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)descriptor error:(NSError **)error;
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error;
@end
@protocol MTLDepthStencilState @end
@interface MTLStencilDescriptor : NSObject
@property NSUInteger stencilCompareFunction;
@property NSUInteger stencilFailureOperation;
@property NSUInteger depthFailureOperation;
@property NSUInteger depthStencilPassOperation;
@property uint32_t readMask;
@property uint32_t writeMask;
@end
@interface MTLDepthStencilDescriptor : NSObject
@property NSUInteger depthCompareFunction;
@property(nonatomic, getter=isDepthWriteEnabled) BOOL depthWriteEnabled;
@property(copy) MTLStencilDescriptor *frontFaceStencil;
@property(copy) MTLStencilDescriptor *backFaceStencil;
@end
@protocol MTLSamplerState @end
@interface MTLSamplerDescriptor : NSObject
@property NSUInteger minFilter;
@property NSUInteger magFilter;
@property NSUInteger mipFilter;
@property NSUInteger maxAnisotropy;
@property NSUInteger sAddressMode;
@property NSUInteger tAddressMode;
@property NSUInteger rAddressMode;
@property NSUInteger compareFunction;
@property float lodMinClamp;
@property float lodMaxClamp;
@end
@protocol MTLBlitCommandEncoder
- (void)copyFromTexture:(id<MTLTexture>)src toTexture:(id<MTLTexture>)dst;
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl
           sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)sz toTexture:(id<MTLTexture>)dst
       destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl destinationOrigin:(MTLOrigin)doff;
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)so toBuffer:(id<MTLBuffer>)dst
     destinationOffset:(NSUInteger)doff size:(NSUInteger)sz;
- (void)copyFromBuffer:(id<MTLBuffer>)src sourceOffset:(NSUInteger)so
     sourceBytesPerRow:(NSUInteger)bpr sourceBytesPerImage:(NSUInteger)bpi
            sourceSize:(MTLSize)sz toTexture:(id<MTLTexture>)dst
      destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl
     destinationOrigin:(MTLOrigin)doff;
- (void)copyFromTexture:(id<MTLTexture>)src sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl
           sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)sz
               toBuffer:(id<MTLBuffer>)dst destinationOffset:(NSUInteger)doff
     destinationBytesPerRow:(NSUInteger)bpr destinationBytesPerImage:(NSUInteger)bpi;
- (void)endEncoding;
@end
@protocol MTLRenderCommandEncoder
- (void)setVertexBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setVertexBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setFragmentBuffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setFragmentBufferOffset:(NSUInteger)offset atIndex:(NSUInteger)index;
- (void)setDepthStencilState:(id<MTLDepthStencilState>)state;
- (void)setVertexTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index;
- (void)setFragmentTexture:(id<MTLTexture>)texture atIndex:(NSUInteger)index;
- (void)setVertexSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index;
- (void)setFragmentSamplerState:(id<MTLSamplerState>)sampler atIndex:(NSUInteger)index;
- (void)setViewport:(MTLViewport)vp;
- (void)setScissorRect:(MTLScissorRect)rect;
- (void)setCullMode:(NSUInteger)mode;
- (void)setFrontFacingWinding:(NSUInteger)winding;
- (void)setTriangleFillMode:(NSUInteger)mode;
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp;
- (void)setDepthClipMode:(NSUInteger)mode;
- (void)setStencilReferenceValue:(uint32_t)ref;
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a;
- (void)setVisibilityResultMode:(NSUInteger)mode offset:(NSUInteger)offset;
- (void)setColorStoreAction:(NSUInteger)action atIndex:(NSUInteger)index;
- (void)setDepthStoreAction:(NSUInteger)action;
- (void)setStencilStoreAction:(NSUInteger)action;
- (void)drawIndexedPrimitives:(NSUInteger)type indexCount:(NSUInteger)count indexType:(NSUInteger)indexType
                  indexBuffer:(id<MTLBuffer>)indices indexBufferOffset:(NSUInteger)offset
                instanceCount:(NSUInteger)instances baseVertex:(NSInteger)base baseInstance:(NSUInteger)first;
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)state;
- (void)setVertexBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)setFragmentBytes:(const void *)bytes length:(NSUInteger)length atIndex:(NSUInteger)index;
- (void)drawPrimitives:(NSUInteger)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count;
- (void)drawPrimitives:(NSUInteger)type vertexStart:(NSUInteger)start vertexCount:(NSUInteger)count
         instanceCount:(NSUInteger)insts baseInstance:(NSUInteger)baseInst;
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
- (id<MTLBlitCommandEncoder>)blitCommandEncoder;
- (id<MTLComputeCommandEncoder>)computeCommandEncoder;
- (void)commit;
- (void)presentDrawable:(id<MTLDrawable>)drawable;
- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(double)duration;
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
@property(readonly) BOOL supportsBCTextureCompression;
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(NSUInteger)options;
- (id<MTLBuffer>)newBufferWithBytes:(const void *)data length:(NSUInteger)length options:(NSUInteger)options;
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)desc;
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)desc;
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)desc error:(NSError **)error;
- (id<MTLLibrary>)newLibraryWithSource:(NSString *)source options:(id)options error:(NSError **)error;
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc
                                                          error:(NSError **)error;
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)desc
                                                           options:(NSUInteger)options
                                                        reflection:(id *)reflection
                                                             error:(NSError **)error;
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)error;
- (id<MTLCommandQueue>)newCommandQueue;
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)desc;
@property(readonly) NSString *name;
@end
@protocol MTLFXTemporalScaler;
@protocol MTLFence;
@interface MTLFXTemporalScalerDescriptor : NSObject
@property(nonatomic) NSUInteger colorTextureFormat;
@property(nonatomic) NSUInteger depthTextureFormat;
@property(nonatomic) NSUInteger motionTextureFormat;
@property(nonatomic) NSUInteger outputTextureFormat;
@property(nonatomic) NSUInteger inputWidth;
@property(nonatomic) NSUInteger inputHeight;
@property(nonatomic) NSUInteger outputWidth;
@property(nonatomic) NSUInteger outputHeight;
@property(nonatomic, getter=isAutoExposureEnabled) BOOL autoExposureEnabled;
@property(nonatomic) BOOL requiresSynchronousInitialization;
@property(nonatomic, getter=isInputContentPropertiesEnabled) BOOL inputContentPropertiesEnabled;
@property(nonatomic) float inputContentMinScale;
@property(nonatomic) float inputContentMaxScale;
@property(nonatomic, getter=isReactiveMaskTextureEnabled) BOOL reactiveMaskTextureEnabled;
@property(nonatomic) NSUInteger reactiveMaskTextureFormat;
- (id<MTLFXTemporalScaler>)newTemporalScalerWithDevice:(id<MTLDevice>)device;
+ (BOOL)supportsDevice:(id<MTLDevice>)device;
+ (float)supportedInputContentMinScaleForDevice:(id<MTLDevice>)device;
+ (float)supportedInputContentMaxScaleForDevice:(id<MTLDevice>)device;
@end
@protocol MTLFXTemporalScaler
@property(readonly, nonatomic) NSUInteger colorTextureUsage;
@property(readonly, nonatomic) NSUInteger depthTextureUsage;
@property(readonly, nonatomic) NSUInteger motionTextureUsage;
@property(readonly, nonatomic) NSUInteger outputTextureUsage;
@property(readonly, nonatomic) NSUInteger reactiveTextureUsage;
@property(nonatomic) NSUInteger inputContentWidth;
@property(nonatomic) NSUInteger inputContentHeight;
@property(nonatomic, retain) id<MTLTexture> colorTexture;
@property(nonatomic, retain) id<MTLTexture> depthTexture;
@property(nonatomic, retain) id<MTLTexture> motionTexture;
@property(nonatomic, retain) id<MTLTexture> outputTexture;
@property(nonatomic, retain) id<MTLTexture> exposureTexture;
@property(nonatomic, retain) id<MTLTexture> reactiveMaskTexture;
@property(nonatomic) float preExposure;
@property(nonatomic) float jitterOffsetX;
@property(nonatomic) float jitterOffsetY;
@property(nonatomic) float motionVectorScaleX;
@property(nonatomic) float motionVectorScaleY;
@property(nonatomic) BOOL reset;
@property(nonatomic, getter=isDepthReversed) BOOL depthReversed;
@property(nonatomic, retain) id<MTLFence> fence;
- (void)encodeToCommandBuffer:(id<MTLCommandBuffer>)commandBuffer;
@end
extern id<MTLDevice> MTLCreateSystemDefaultDevice(void) __attribute__((ns_returns_retained));
extern double CACurrentMediaTime(void);
@interface CAMetalLayer : CALayer
@property(strong) id<MTLDevice> device;
@property BOOL framebufferOnly;
@property NSUInteger pixelFormat;
@property CGSize drawableSize;
- (id<CAMetalDrawable>)nextDrawable;
@end
#endif
