// iOS 原生宿主公共头文件（UIKit + CoreGraphics + CoreText + CADisplayLink 120Hz 触屏惯性 + UIAccessibility）：
// 零 JIT 嵌入式 QuickJS-NG 完全符合 App Store 审核规范 2.5.2，同一份 .vue / .tsx 业务代码零修改直接挂载。
#pragma once
#ifdef KUAW_IOS_STUB_HEADER
#import KUAW_IOS_STUB_HEADER
#else
#import <UIKit/UIKit.h>
#endif
#include "kuaw.h"

@interface KuawIOSView : UIView <UITextFieldDelegate, UITextViewDelegate>
- (void)renderNow;
@end

@interface KuawIOSViewController : UIViewController
@property(nonatomic, strong, readonly) KuawIOSView *kuawView;
@end

#ifdef __cplusplus
extern "C" {
#endif
/** 创建承载当前 kuaw 业务树的 iOS 根视图控制器（自动同步灵动岛/底部手势条安全区内边距与 2x/3x Retina 缩放） */
KuawIOSViewController *kuaw_ios_make_root_controller(const char *title, const char *js_path);
/** SceneDelegate / AppDelegate 显式上报前后台与内存告警状态（LIFE_ACTIVE / LIFE_INACTIVE / LIFE_BACKGROUND / LIFE_MEMORY_WARNING） */
void kuaw_ios_notify_lifecycle(uint32_t state);
/** 注册可选自定义 NSURLProtocol（用于离线内嵌协议路由或无网络沙箱单测拦截） */
void kuaw_ios_register_url_protocol(Class proto_cls);
#ifdef __cplusplus
}
#endif
