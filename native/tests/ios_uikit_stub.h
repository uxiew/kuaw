// macOS CommandLineTools 下用于以 ASan + UBSan 真机编译并运行 native/platform/ios/ios.m 的最小 UIKit 桩：
// 底层直连真实的 Apple CoreGraphics / CoreText（CTFont + CGColor + CGBitmapContext），从而对 ios.m 中的中日韩折行测量、
// 圆角边框、三次贝塞尔 <Svg> 光栅化、三态输入预编辑（markedTextRange）、120Hz 触屏惯性与 VoiceOver 元素树执行 100% 真实内存校验。
#pragma once
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <QuartzCore/QuartzCore.h>

#define CADisplayLink KuawStubDisplayLink

typedef struct UIEdgeInsets {
  CGFloat top, left, bottom, right;
} UIEdgeInsets;
static const UIEdgeInsets UIEdgeInsetsZero = {0, 0, 0, 0};
static inline UIEdgeInsets UIEdgeInsetsMake(CGFloat t, CGFloat l, CGFloat b, CGFloat r) {
  UIEdgeInsets e = {t, l, b, r};
  return e;
}

typedef CGFloat UIFontWeight;
static const UIFontWeight UIFontWeightRegular = 0.0;
static const UIFontWeight UIFontWeightSemibold = 0.3;

typedef NSInteger UIViewContentMode;
enum { UIViewContentModeRedraw = 3 };

typedef NSInteger UITextBorderStyle;
enum { UITextBorderStyleNone = 0 };

typedef NSUInteger UIControlEvents;
enum { UIControlEventEditingChanged = 1 << 17 };

typedef NSInteger UIGestureRecognizerState;
enum { UIGestureRecognizerStatePossible = 0, UIGestureRecognizerStateBegan = 1 };

typedef NSInteger UIAlertControllerStyle;
enum { UIAlertControllerStyleActionSheet = 0, UIAlertControllerStyleAlert = 1 };

typedef NSInteger UIAlertActionStyle;
enum { UIAlertActionStyleDefault = 0, UIAlertActionStyleCancel = 1, UIAlertActionStyleDestructive = 2 };

typedef uint64_t UIAccessibilityTraits;
enum {
  UIAccessibilityTraitNone = 0,
  UIAccessibilityTraitButton = 1 << 0,
  UIAccessibilityTraitImage = 1 << 2,
  UIAccessibilityTraitStaticText = 1 << 6,
  UIAccessibilityTraitAdjustable = 1 << 12
};

@interface UIColor : NSObject
@property(nonatomic, readonly) CGColorRef CGColor;
+ (instancetype)colorWithRed:(CGFloat)r green:(CGFloat)g blue:(CGFloat)b alpha:(CGFloat)a;
+ (UIColor *)clearColor;
@end

@interface UIFont : NSObject
+ (UIFont *)systemFontOfSize:(CGFloat)size weight:(UIFontWeight)weight;
+ (UIFont *)monospacedSystemFontOfSize:(CGFloat)fontSize weight:(UIFontWeight)weight;
@end

@interface UIScreen : NSObject
@property(nonatomic, assign) CGRect bounds;
@property(nonatomic, assign) CGFloat scale;
+ (UIScreen *)mainScreen;
@end

@interface UIWindow : NSObject
@property(nonatomic, strong) UIScreen *screen;
@end

@interface UIApplication : NSObject
@property(nonatomic, assign) NSInteger applicationIconBadgeNumber;
+ (UIApplication *)sharedApplication;
- (void)openURL:(NSURL *)url options:(NSDictionary *)options completionHandler:(void (^)(BOOL success))completion;
@end

@interface NSValue (KuawUIKitStub)
+ (NSValue *)valueWithCGRect:(CGRect)rect;
@property(nonatomic, readonly) CGRect CGRectValue;
@end

@class UIView;

@interface UITouch : NSObject
@property(nonatomic, assign) CGPoint pt;
@property(nonatomic, assign) NSTimeInterval timestamp;
- (CGPoint)locationInView:(UIView *)view;
@end

@interface UIEvent : NSObject
@end

@interface UIGestureRecognizer : NSObject
@property(nonatomic, assign) UIGestureRecognizerState state;
@property(nonatomic, weak) id target;
@property(nonatomic, assign) SEL action;
@property(nonatomic, assign) CGPoint mockPoint;
- (instancetype)initWithTarget:(id)target action:(SEL)action;
- (CGPoint)locationInView:(UIView *)view;
@end

@interface UILongPressGestureRecognizer : UIGestureRecognizer
@property(nonatomic, assign) NSTimeInterval minimumPressDuration;
@end

@interface KuawStubDisplayLink : NSObject
@property(nonatomic, weak) id target;
@property(nonatomic, assign) SEL selector;
@property(nonatomic, assign) BOOL paused;
@property(nonatomic, assign) CFTimeInterval timestamp;
+ (instancetype)displayLinkWithTarget:(id)target selector:(SEL)sel;
- (void)addToRunLoop:(NSRunLoop *)runloop forMode:(NSRunLoopMode)mode;
@end

@interface UIView : NSObject
@property(nonatomic, assign) CGRect frame;
@property(nonatomic, assign) CGRect bounds;
@property(nonatomic, assign) BOOL opaque;
@property(nonatomic, assign) BOOL hidden;
@property(nonatomic, assign) CGFloat alpha;
@property(nonatomic, assign) BOOL clipsToBounds;
@property(nonatomic, assign) BOOL multipleTouchEnabled;
@property(nonatomic, assign) BOOL isFirstResponder;
@property(nonatomic, assign) UIViewContentMode contentMode;
@property(nonatomic, assign) CGFloat contentScaleFactor;
@property(nonatomic, assign) UIEdgeInsets safeAreaInsets;
@property(nonatomic, strong) UIWindow *window;
@property(nonatomic, strong) UIColor *backgroundColor;
@property(nonatomic, strong, readonly) NSMutableArray<UIView *> *subviews;
@property(nonatomic, strong, readonly) NSMutableArray<UIGestureRecognizer *> *gestureRecognizers;
- (instancetype)initWithFrame:(CGRect)frame;
- (void)addSubview:(UIView *)view;
- (void)addGestureRecognizer:(UIGestureRecognizer *)gr;
- (void)setNeedsDisplay;
- (void)setNeedsDisplayInRect:(CGRect)rect;
- (void)layoutSubviews;
- (void)safeAreaInsetsDidChange;
- (void)drawRect:(CGRect)rect;
- (CGRect)convertRect:(CGRect)rect fromView:(UIView *)view;
- (BOOL)becomeFirstResponder;
- (BOOL)endEditing:(BOOL)force;
- (void)touchesBegan:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event;
- (void)touchesMoved:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event;
- (void)touchesEnded:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event;
- (void)touchesCancelled:(NSSet<UITouch *> *)touches withEvent:(UIEvent *)event;
- (NSArray *)accessibilityElements;
@end

@class UITextField, UITextView;

@protocol UITextFieldDelegate <NSObject>
@optional
- (BOOL)textFieldShouldReturn:(UITextField *)textField;
@end

@protocol UITextViewDelegate <NSObject>
@optional
- (void)textViewDidChange:(UITextView *)textView;
@end

@interface UITextRange : NSObject
@end

@interface UITextField : UIView
@property(nonatomic, assign) UITextBorderStyle borderStyle;
@property(nonatomic, assign) BOOL secureTextEntry;
@property(nonatomic, weak) id<UITextFieldDelegate> delegate;
@property(nonatomic, copy) NSString *text;
@property(nonatomic, copy) NSString *placeholder;
@property(nonatomic, strong) UIFont *font;
@property(nonatomic, strong) UIColor *textColor;
@property(nonatomic, strong) UITextRange *markedTextRange;
- (void)addTarget:(id)target action:(SEL)action forControlEvents:(UIControlEvents)controlEvents;
- (void)unmarkText;
@end

@interface KuawStubTextContainer : NSObject
@property(nonatomic, assign) CGFloat lineFragmentPadding;
@end

@interface UITextView : UIView
@property(nonatomic, assign) UIEdgeInsets textContainerInset;
@property(nonatomic, strong) KuawStubTextContainer *textContainer;
@property(nonatomic, weak) id<UITextViewDelegate> delegate;
@property(nonatomic, copy) NSString *text;
@property(nonatomic, strong) UIFont *font;
@property(nonatomic, strong) UIColor *textColor;
@property(nonatomic, strong) UITextRange *markedTextRange;
- (void)unmarkText;
@end

@interface UIPasteboard : NSObject
@property(nonatomic, copy) NSString *string;
+ (UIPasteboard *)generalPasteboard;
@end

@interface UIPopoverPresentationController : NSObject
@property(nonatomic, weak) UIView *sourceView;
@property(nonatomic, assign) CGRect sourceRect;
@end

@interface UIAlertAction : NSObject
@property(nonatomic, copy) NSString *title;
@property(nonatomic, assign) UIAlertActionStyle style;
@property(nonatomic, assign) BOOL enabled;
@property(nonatomic, copy) void (^handler)(UIAlertAction *);
+ (instancetype)actionWithTitle:(NSString *)title style:(UIAlertActionStyle)style handler:(void (^)(UIAlertAction *))handler;
@end

@interface UIAlertController : NSObject
@property(nonatomic, strong, readonly) NSMutableArray<UIAlertAction *> *actions;
@property(nonatomic, strong) UIPopoverPresentationController *popoverPresentationController;
+ (instancetype)alertControllerWithTitle:(NSString *)title message:(NSString *)msg preferredStyle:(UIAlertControllerStyle)style;
- (void)addAction:(UIAlertAction *)action;
@end

@interface UIActivityViewController : NSObject
@property(nonatomic, copy, readonly) NSArray *activityItems;
@property(nonatomic, copy) NSString *subject;
@property(nonatomic, strong) UIPopoverPresentationController *popoverPresentationController;
@property(nonatomic, copy) void (^completionWithItemsHandler)(NSString *activityType, BOOL completed, NSArray *returnedItems, NSError *activityError);
- (instancetype)initWithActivityItems:(NSArray *)activityItems applicationActivities:(NSArray *)applicationActivities;
@end

@interface UIViewController : NSObject
@property(nonatomic, strong) UIView *view;
@property(nonatomic, copy) NSString *title;
@property(nonatomic, strong) id presentedVC;
- (void)loadView;
- (void)viewDidLoad;
- (void)presentViewController:(id)viewControllerToPresent animated:(BOOL)flag completion:(void (^)(void))completion;
@end

@interface UIAccessibilityElement : NSObject
@property(nonatomic, weak) id accessibilityContainer;
@property(nonatomic, copy) NSString *accessibilityLabel;
@property(nonatomic, copy) NSString *accessibilityValue;
@property(nonatomic, copy) NSString *accessibilityHint;
@property(nonatomic, assign) CGRect accessibilityFrameInContainerSpace;
@property(nonatomic, assign) UIAccessibilityTraits accessibilityTraits;
- (instancetype)initWithAccessibilityContainer:(id)container;
- (BOOL)accessibilityActivate;
@end

CGContextRef UIGraphicsGetCurrentContext(void);
static NSNotificationName const UIAccessibilityReduceMotionStatusDidChangeNotification = @"KuawStubReduceMotion";
static NSNotificationName const UIKeyboardWillChangeFrameNotification = @"KuawStubKeyboardWillChangeFrame";
static NSNotificationName const UIKeyboardWillHideNotification = @"KuawStubKeyboardWillHide";
static NSString *const UIKeyboardFrameEndUserInfoKey = @"KuawStubKeyboardFrameEndKey";
static NSNotificationName const UIApplicationDidBecomeActiveNotification = @"KuawStubAppDidBecomeActive";
static NSNotificationName const UIApplicationWillResignActiveNotification = @"KuawStubAppWillResignActive";
static NSNotificationName const UIApplicationDidEnterBackgroundNotification = @"KuawStubAppDidEnterBackground";
static NSNotificationName const UIApplicationDidReceiveMemoryWarningNotification = @"KuawStubAppMemoryWarning";
static BOOL g_stub_reduce;
static inline BOOL UIAccessibilityIsReduceMotionEnabled(void) { return g_stub_reduce; }
void KuawIOSSetTestContext(CGContextRef ctx);
