#import <AppKit/AppKit.h>
#include "kuaw.h"
#ifdef KUAW_WITH_EXT
#include "kuaw_ext.h"
#endif
#import <IOSurface/IOSurfaceObjC.h>
// 每个窗口一份：系统窗口、画布、输入框控件，挂在 KWin.plat 上。下面的 g_win、g_doc 这些名字说的都是当前窗口（g_kw）的
#define CANVAS_MAX 2 // 常驻单张前台 IOSurface（小脏区原地微秒修补）；仅调窗/开关大弹窗时按需启用瞬态后备缓冲并在静止 0.25s 后立即回收
#define CANVAS_STALE 8
typedef struct {
  uint32_t batches, full_batches;
  double area_sum, vp_sum;
  KDamage last;
} MacDamageStats;
typedef struct {
  NSWindow *win;
  NSView *doc, *clip, *canvas; // clip：输入框只露一半时把它裁掉
  NSScrollView *scroll;
  NSVisualEffectView *glass; // 毛玻璃，垫在 scroll 后面。没开就是 nil
  NSTextField *edit;
  NSSecureTextField *secure;
  NSString *marked; // 自绘表面里正在组的拼音。输入框的归系统控件管，不在这里
  id scroll_watch;
  uint32_t marked_for, titlebar, bg_rgba;
  bool active_secure, was_multi, logical_vis, logical_max, logical_full, has_logical_pos, logical_topmost, inc_on, fs_transition, syncing_tl, need_relief;
  float logical_x, logical_y, min_w, min_h, tb_h, tb_x, tb_orig_h, tb_orig_x, tb_orig_y, tb_pitch;
  int dark, front; // dark：上一次按页面底色判断出来的深浅，-1 = 还没判断过，或者要重新刷一遍。front：屏幕上是哪张画布
  IOSurface *surf[CANVAS_MAX];
  CGContextRef ctx[CANVAS_MAX], inc_ctx;
  NSRect stale[CANVAS_MAX][CANVAS_STALE]; // 这张画布落后于屏幕的区域，用之前要从屏幕那张补过来
  uint32_t nstale[CANVAS_MAX];
  size_t cw, ch, inc_pw, inc_ph;
  CGFloat cscale, inc_scale, last_doc_w, last_doc_h;
  NSPoint org; // 文档原点在画布里的位置，整页滚动时会变
  CFRunLoopTimerRef idle;
  uint8_t *inc_px; // inc_*：测试用，另攒一份增量画面和整窗重画比
  MacDamageStats stats;
} MacWin;
extern MacWin g_main_mw;
static inline MacWin *mw(void) { return g_kw->plat ? (MacWin *)g_kw->plat : &g_main_mw; }
#define g_win (mw()->win)
#define g_doc (mw()->doc)
#define g_edit (mw()->edit)
#define g_scroll (mw()->scroll)
extern FrameInfo g_fi; // 最近一帧的耗时
extern uint32_t g_frames, g_rejects, g_draws;
extern bool g_mac_capturing; // 截图期间置 true：画布按当前状态现画
void mac_open(const char *title, int w, int h, bool visible);
void mac_render(void);
void mac_apply(const uint8_t *b, size_t n); // 只执行，不画
void mac_anim_clock(void);                  // 收完一批帧后调：有动画就开帧时钟，没有就停
uint32_t mac_anim_steps(bool *running, bool *vsync, double *total_ms, double *max_ms); // 帧时钟走过多少步、现在开没开、是不是跟着显示器、一共和最多花了多少毫秒（测试观测用）
uint32_t mac_glass(void);                   // 当前毛玻璃：0 没开，1 开着且窗口已经透明，2 开着但窗口还不透明（测试观测用）
NSTextView *mac_editor(void);               // 当前活跃输入框的底层编辑视图（单行/密码/多行通用）
NSView *mac_edit_box_view(void);            // 当前活跃输入框的定位视图
bool mac_edit_visible(void);                // 系统输入框是否正在显示
void mac_mock_menu(const char *pick);       // 自动化测试预设下一次原生菜单选项（NULL = 清除）
void mac_mock_dialog(const char *path);     // 自动化测试预设下一次原生文件框返回路径（NULL = 清除）
const char *mac_last_menu(void);            // 最近一次请求弹出的菜单序列化内容
const char *mac_clip_peek(void);            // 读取宿主剪贴板当前文本（测试观测用）
uint32_t mac_tray_flags(void);              // 当前系统托盘标记（TRAY_*）
const char *mac_tray_spec(void);            // 当前系统托盘序列化定义（测试观测用）
uint32_t mac_global_key_count(void);        // 当前激活的系统级全局唤醒热键数
void mac_win_front(void);                  // 当前窗口放到最前面，藏着、最小化的也放出来
bool mac_win_logical_visible(void);         // 当前窗口逻辑可见态（兼容 KUAW_HIDDEN）
bool mac_sim_tray_click(const char *id);    // 模拟点击托盘图标（NULL/""）或菜单项（id）
bool mac_sim_win_close(void);               // 模拟点击窗口关闭按钮（返回 true 表示被 closeToTray 拦截隐藏）
uint32_t mac_sim_global_key(const char *q); // 模拟触发全局热键（传槽位号或组合键如 Mod+Shift+K，返回命中的槽位号）

typedef struct {
  uint32_t pw, ph, diff_exact, diff_over1, max_diff, first_x, first_y;
  uint32_t canvas_over1; // 屏幕上那张画布和全新重画相差超过 1 级的像素数；尺寸对不上记 UINT32_MAX
  double scale;
} MacPixDiff;
typedef struct {
  double mean_r, mean_g, mean_b, mean_a, ink_ratio, edge_energy;
  uint32_t width_px, height_px, fnv1a;
} MacGoldenRegion;
void mac_damage_stats(MacDamageStats *out, bool reset);
void mac_pixdiff_enable(bool on);
bool mac_pixdiff_check(MacPixDiff *out);
bool mac_golden_region(float x, float y, float w, float h, int corrupt_dx, MacGoldenRegion *out);
bool mac_shot_with_tl(const char *path);
