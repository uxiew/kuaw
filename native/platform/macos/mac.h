#import <AppKit/AppKit.h>
#include "kuaw.h"
extern NSWindow *g_win;
extern NSView *g_doc;
extern NSTextField *g_edit;
extern FrameInfo g_fi; // 最近一帧的耗时
extern uint32_t g_frames, g_rejects, g_draws;
void mac_open(const char *title, int w, int h, bool visible);
void mac_render(void);
void mac_apply(const uint8_t *b, size_t n); // 只执行，不画
NSTextView *mac_editor(void);               // 当前活跃输入框的底层编辑视图（单行/密码/多行通用）
NSView *mac_edit_box_view(void);            // 当前活跃输入框的定位视图
bool mac_edit_visible(void);                // 系统输入框是否正在显示
void mac_mock_menu(const char *pick);       // 自动化测试预设下一次原生菜单选项（NULL = 清除）
void mac_mock_dialog(const char *path);     // 自动化测试预设下一次原生文件框返回路径（NULL = 清除）
const char *mac_last_menu(void);            // 最近一次请求弹出的菜单序列化内容
const char *mac_clip_peek(void);            // 读取宿主剪贴板当前文本（测试观测用）
