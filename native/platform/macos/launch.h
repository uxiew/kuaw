// macOS 的启动：自定义链接、用本应用打开文件、点程序坞图标、开机自启。都走系统接口，单实例在 core/launch.c。只被 app.m 包含。
#pragma once
#import <Cocoa/Cocoa.h>
#include <dlfcn.h>
#include <objc/message.h>
#include "mac.h"

static void mac_front(void) { // 主窗口弄到最前面，藏进托盘的也放出来。只在主线程上调
  IN_WIN(0);
  mac_win_front();
}
static void launch_front(const char *token) { dispatch_async(dispatch_get_main_queue(), ^{ mac_front(); }); }

@interface KLaunch : NSObject
@end
@implementation KLaunch
- (void)say:(NSArray<NSString *> *)args {
  NSString *s = [@"\x1f" stringByAppendingString:[args componentsJoinedByString:@"\x1f"]]; // 系统不告诉我们从哪个目录打开的，当前目录留空
  const char *u = s.UTF8String;
  launch_say(u, strlen(u));
  mac_front();
}
- (void)openURL:(NSAppleEventDescriptor *)e reply:(NSAppleEventDescriptor *)r {
  NSString *u = [e paramDescriptorForKeyword:keyDirectObject].stringValue;
  if (u) [self say:@[ u ]];
}
- (void)openFiles:(NSAppleEventDescriptor *)e reply:(NSAppleEventDescriptor *)r {
  NSAppleEventDescriptor *l = [[e paramDescriptorForKeyword:keyDirectObject] coerceToDescriptorType:typeAEList]; // 只有一个文件时给的不是列表
  NSMutableArray *paths = [NSMutableArray new];
  for (NSInteger i = 1; i <= l.numberOfItems; i++) {
    NSString *p = [l descriptorAtIndex:i].fileURLValue.path;
    if (p) [paths addObject:p];
  }
  if (paths.count) [self say:paths];
}
- (void)reopen:(NSAppleEventDescriptor *)e reply:(NSAppleEventDescriptor *)r { // 点程序坞图标，或者在访达里又双击了一次。窗口藏进托盘之后，这是用户最容易想到的找回办法
  if (![e paramDescriptorForKeyword:'frtv'].booleanValue) mac_front();
}
- (void)hook:(NSNotification *)n { // 太早装会被 NSApp 自己的盖掉，太晚又赶不上带着应用启动的那个链接，只有这一刻合适
  NSAppleEventManager *m = NSAppleEventManager.sharedAppleEventManager;
  [m setEventHandler:self andSelector:@selector(openURL:reply:) forEventClass:kInternetEventClass andEventID:kAEGetURL];
  [m setEventHandler:self andSelector:@selector(openFiles:reply:) forEventClass:kCoreEventClass andEventID:kAEOpenDocuments];
  [m setEventHandler:self andSelector:@selector(reopen:reply:) forEventClass:kCoreEventClass andEventID:kAEReopenApplication];
}
- (void)ready:(NSNotification *)n {
  NSAppleEventDescriptor *e = NSAppleEventManager.sharedAppleEventManager.currentAppleEvent;
  launch_ready(e.eventID == kAEOpenApplication && [e paramDescriptorForKeyword:keyAEPropData].enumCodeValue == keyAELaunchedAsLogInItem);
}
@end

static void mac_launch_hooks(void) { // 在 [NSApp run] 之前调
  static KLaunch *k;
  k = [KLaunch new];
  [NSNotificationCenter.defaultCenter addObserver:k selector:@selector(hook:) name:NSApplicationWillFinishLaunchingNotification object:nil];
  [NSNotificationCenter.defaultCenter addObserver:k selector:@selector(ready:) name:NSApplicationDidFinishLaunchingNotification object:nil];
}

int launch_auto(int op, char *why, size_t cap) { // 系统的登录项（macOS 13 起）。按需加载，不用的应用不多带一个框架
  static void *fw;
  if (!fw) fw = dlopen("/System/Library/Frameworks/ServiceManagement.framework/ServiceManagement", RTLD_LAZY);
  Class c = NSClassFromString(@"SMAppService");
  id me = c ? ((id(*)(Class, SEL))objc_msgSend)(c, sel_registerName("mainAppService")) : nil;
  NSError *e = nil;
  if (!me || !NSBundle.mainBundle.bundleIdentifier) {
    snprintf(why, cap, "要打成 .app 才能开机自启");
    return AUTO_FAIL;
  }
  if (op != AUTO_GET && !((BOOL(*)(id, SEL, NSError **))objc_msgSend)(me, sel_registerName(op == AUTO_ON ? "registerAndReturnError:" : "unregisterAndReturnError:"), &e) && op == AUTO_ON) {
    snprintf(why, cap, "%s", e.localizedDescription.UTF8String ?: "系统没有同意");
    return AUTO_FAIL;
  }
  NSInteger st = ((NSInteger(*)(id, SEL))objc_msgSend)(me, sel_registerName("status")); // 0 没登记，1 开着，2 等用户在系统设置里同意，3 找不到
  return st == 1 ? AUTO_IS_ON : st == 2 ? AUTO_IS_BLOCKED : AUTO_IS_OFF;
}
