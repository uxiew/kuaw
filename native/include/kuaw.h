// 微内核 ABI：二进制帧协议 v1 + 平台层契约。core/ 只认识 Yoga 的 C 接口，不认识任何操作系统的界面库；
// plat_* 由各平台实现，host_* 由宿主实现。
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef KUAW_MOBILE_CAP
#if defined(__ANDROID__) || defined(KUAW_IOS_STUB_HEADER) || defined(KUAW_MOBILE_HOST) || defined(KUAW_TEST)
#define KUAW_MOBILE_CAP 1
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
#define KUAW_MOBILE_CAP 1
#else
#define KUAW_MOBILE_CAP 0
#endif
#else
#define KUAW_MOBILE_CAP 0
#endif
#endif
#ifdef __cplusplus
extern "C" {
#endif

// ---------- 协议 v1（M2–M4 向后兼容扩展：只追加新指令、节点种类与标记位）----------
// 一帧 = 16 字节帧头 + 指令（全是 u32 / f32）+ 字符串池（UTF-8）。
// 帧头四个字：magic、版本号<<24 | 帧序号、指令条数、字符串池偏移（4 字节对齐）。
// 冻结后只能加新指令，不能改已有指令的参数；要改就升版本号，旧宿主会明确拒收，而不是花屏。
#define KUAW_MAGIC 0x5741554Bu
#define KUAW_VERSION 1u
enum {
  OP_CREATE = 1, // id, kind, sid|flags<<16
  OP_STYLE,      // id, sid|flags<<16
  OP_INSERT,     // parent, id, before（0 = 末尾；已挂着的先摘下，所以也用来移动）
  OP_TEXT,       // id, off, len, ack
  OP_REMOVE,     // id（整棵子树）
  OP_DEFSTYLE,   // sid, KStyle 的 12 个字。对在用的 sid 重发就是换主题
  OP_DEFBP,      // bp（0～65535）, n（1～256）, n×{kind, parent, sid|flags<<16, slots, off, len}。定义后不可改：在用它的表按旧列数读数据
  OP_INST,       // bp, base, parent, before, 按节点顺序：有文字槽的 {off,len}，有样式槽的 {sid|flags<<16}
  OP_STAMP,      // 起点低位, 起点高位, 业务线程 CPU 纳秒, 业务墙钟纳秒（只用于测量）
  OP_VLIST,      // id, 总行数, 行高（对数据表重发可以增减行数）
  OP_INDEX,      // id, 行号（父节点必须是虚拟列表）
  OP_VDATA,      // id, bp, 起始编号, 槽位上限 —— 数据归 C 管，槽位按视口高度由 C 自己建
  OP_ROWS,       // id, 起始行, 行数, 列数, 行数×{行 sid, 列数×{off, len, 单元格 sid}}；sid 为 0 用蓝图里的
  OP_SCROLL,     // id, 滚到的位置 f32（超出会被夹到末尾；支持 K_VLIST 与 K_SCROLL）
  OP_HINT,       // id, off, len（输入框占位提示语 placeholder）
  OP_HOVER,      // id, hover_sid | (press_sid << 16)（0 = 清除；C 主线程零延迟切换悬停与按压样式，天然跟随换主题）
  OP_SPLIT,      // id, size_f32, min_a_f32, min_b_f32（K_SPLIT 分栏：size=0 默认对半，0~1 之间是占比，其余是像素）
  OP_SVG,        // id, mode_flags, vb_w_f32, vb_h_f32, stroke_w_f32, off, len（SVG 路径或完整 <svg> 片段）
  OP_CMD,        // req_id, cmd_kind, arg_a, arg_b, off, len（剪贴板 / 原生弹出菜单 / 原生文件对话框 / 异步与流式 HTTP / 模态根）
  OP_ARIA,       // id, role, off, len（显式无障碍角色与读屏标签 aria-label）
  OP_IMAGE,      // id, fit_mode, fallback_w_f32, fallback_h_f32, off, len（系统原生解码位图：本地路径或 data:image/...;base64,...）
  OP_ANIM,       // id, seq（0 = 播完不用通知）, cfg（见 KANIM_*）, 延迟毫秒, 按通道从低位到高位各一对 {from, to}。同一节点再发一条就整个换掉上一段
  OP_SPANS,      // id, count, count×{start_byte, byte_len, sid | mask<<16}（内联富文本字节分段样式表；count=0 清空）
  OP_STYLE_MORE, // sid, KX_* 掩码, 按位从低到高各自的字。紧跟在同一个 sid 的 DEFSTYLE 后面；重发 DEFSTYLE 会清掉它
  OP_WINDOW,     // id（K_WINDOW）, 宽, 高, 最小宽, 最小高（都是 f32，0 = 不指定）, off, len（标题）。打开之后重发就是改标题、改大小
  OP_MAX
};
enum { K_BOX, K_TEXT, K_BUTTON, K_INPUT, K_VLIST, K_SCROLL, K_SPLIT, K_SVG, K_IMAGE, K_SURFACE, K_WINDOW }; // K_WINDOW：桌面上的另一个系统窗口，只能插到 1 号根下
enum {
  NF_CLICK = 1,   // 可左键点击（@click）
  NF_HIDE = 2,    // 隐藏（v-show="false"）
  NF_HOVER = 4,   // 监听子树悬停进出（@mouseenter / @mouseleave）
  NF_CTX = 8,     // 监听右键上下文菜单（@contextmenu / @row-context）
  NF_PASS = 16,   // 输入框密码态（password）
  NF_MULTI = 32,  // 输入框多行态（multiline）
  NF_FLOAT = 64,  // 顶层浮动层（脱离常规流，按绝对定位锚定父容器左上角，穿透裁剪区）
  NF_DRAG = 128,  // 可拖拽手柄（@drag：鼠标/触屏按下捕获拖拽并派发 EV_DRAG，自动显示拖拽光标）
  NF_SELECT = 256, // 静态文本鼠标划词选中（selectable：自身为 K_TEXT 或由父容器向下继承，零原生编辑控件）
  NF_LAZY = 512,  // 和 NF_DRAG 一起用（draggable）：按下先当点击，移过几个像素才算拖，这样的东西既能点又能拖。只管鼠标，触屏上照旧是点和滚动
  NF_ALL = 1023
};
enum { BP_TEXT = 1, BP_STYLE = 2, BP_STATIC = 4 }; // 蓝图节点的槽
enum {
  EV_PRESS = 1,
  EV_INPUT,
  EV_RANGE,
  EV_ROW,
  EV_ENTER,       // 鼠标进入节点子树
  EV_LEAVE,       // 鼠标离开节点子树
  EV_CONTEXT,     // 右键节点：payload 为 "x,y"（窗口布局坐标）
  EV_SPLIT,       // 拖动分栏条：payload 为新主栏尺寸 "size"，原来给的是占比就还是占比
  EV_SCROLL,      // 用户滚动 ScrollView / 拖动滚动条：payload 为当前滚动偏移 "scroll"
  EV_ROW_CTX,     // 右键 VirtualTable 某一行：seq 为行号，payload 为 "x,y"
  EV_REPLY,       // OP_CMD 原生桌面能力异步结果：node 为 req_id，seq 为状态（1=成功/选中，0=取消/空），payload 为 UTF-8 结果
  EV_VIEWPORT,    // 视口尺寸 / DPI 缩放 / 安全区变化：payload 为 "w,h,scale,top,right,bottom,left"
  EV_KEY,         // 键盘快捷键与工作台导航：node 为当前输入框 ID（无则 0），seq 为 KMOD_* 掩码，payload 为标准键名
  EV_DRAG,        // 拖拽手柄（NF_DRAG）：node 为手柄 ID，seq 为阶段（0=开始，1=移动，2=松开，3=取消，只有 NF_LAZY 会取消），payload 为 "dx,dy,x,y"
  EV_HTTP_STREAM, // 流式 HTTP 事件：node 为 req_id，seq >= 100 为响应头到达(status)，1=Base64 数据块，2=EOF，0=错误/中止
  EV_TRAY,        // 系统状态栏托盘事件：seq 为动作（0=激活主图标，1=点选托盘菜单项 payload 为 id，2=拦截关闭隐藏至托盘）
  EV_GLOBAL_KEY,  // 系统级全局唤醒热键：node 为 hotkey_id，seq 为 KMOD_* 掩码，payload 为标准键名
  EV_EXT,         // 原生 C 扩展插件异步推送事件：payload 为 "ext\tevent\njson"
  EV_ANIM_DONE,   // 动画自然播完：seq 是 OP_ANIM 给的序号。中途被换掉、取消、节点被删都不发，所以收到的一定不是过期的
  EV_DROP,        // 操作系统外部文件拖入窗口：node 为命中节点，seq 为 DROP_* 阶段，payload 为 "x,y\n/abs/path1\n..."
  EV_LIFECYCLE,   // 应用前后台与系统内存告警生命周期：seq 为 LIFE_* 阶段，payload 为 "active"|"inactive"|"background"|"memory-warning"
  EV_APP_MENU,    // 系统顶部原生菜单栏点击事件：payload 为菜单项 id
  EV_SURFACE,     // 自绘表面的键盘焦点变了：node 为表面 ID，seq 1=拿到，0=失去
  EV_WINDOW,      // 窗口：node 为 K_WINDOW 编号（主窗口是 1），seq 见 WINEV_*
  EV_WS,          // WebSocket：node 为连接编号，seq 见 WSEV_*
  EV_LAUNCH,      // 启动或者又被启动了一次：node 见 LAUNCH_*，payload 为 “当前目录\x1f参数\x1f参数…”
  EV_BLOCK = 91,
  EV_MEM = 92,
  EV_TEST = 93
};
enum { DROP_OVER = 1, DROP_LEAVE = 2, DROP_DROP = 3 };
enum { WINEV_CLOSE = 1, WINEV_FOCUS = 2, WINEV_BLUR = 3 }; // CLOSE 是用户点了关闭，窗口还开着，业务把节点删了才真关
// OPEN 带服务端选中的子协议；TEXT 是原文，BIN 是 Base64；SENT 是又有多少字节交给了系统（十进制）；
// CLOSE 只来一次，之后这个编号不再有事件："关闭码\t是不是正常关的(1/0)\t原因"。没正常关时，原因是给人看的出错说明
enum { LAUNCH_FIRST = 1, LAUNCH_LOGIN = 2 }; // LOGIN：开机自启带起来的
enum { WSEV_OPEN = 1, WSEV_TEXT = 2, WSEV_BIN = 3, WSEV_SENT = 4, WSEV_CLOSE = 5 };
enum { LIFE_ACTIVE = 1, LIFE_INACTIVE = 2, LIFE_BACKGROUND = 3, LIFE_MEMORY_WARNING = 4 };
#ifndef KUAW_KMOD_ABI_DEFINED
#define KUAW_KMOD_ABI_DEFINED 1
enum {
  KMOD_CTRL = 1,
  KMOD_META = 2,
  KMOD_ALT = 4,
  KMOD_SHIFT = 8,
  KMOD_PRIMARY = 16 // 跨平台主快捷键修饰符：macOS/iOS 为 Command(⌘)，Windows/Linux/Android 为 Ctrl
};
#endif
// 不放进上面那组：那组和 kuaw_ext.h 是同一份，谁先被引入就用谁的，而插件用不着这个
enum { KMOD_BACK = 32 }; // 这个 Escape 是安卓返回键变来的。界面上没人要，JS 得回 APP_OP_BACK，否则用户按返回退不出去
enum { CUR_ARROW = 0, CUR_IBEAM = 1, CUR_COL_RESIZE = 2, CUR_ROW_RESIZE = 3, CUR_POINTER = 4, CUR_GRAB = 5, CUR_GRABBING = 6, CUR_MAX };
enum { DOWN_NONE = 0, DOWN_DRAG = 1, DOWN_INPUT = 2, DOWN_PRESS = 3, DOWN_SELECT = 4, DOWN_SURFACE = 5 };
enum { SVG_STROKE = 1, SVG_FILL = 2, SVG_EVENODD = 4 };
enum { SVG_M = 0, SVG_L = 1, SVG_C = 2, SVG_Z = 3 };
enum { IMG_FIT_CONTAIN = 0, IMG_FIT_COVER = 1, IMG_FIT_FILL = 2 };
enum { IMG_FMT_NONE = 0, IMG_FMT_PNG = 1, IMG_FMT_JPEG = 2, IMG_FMT_GIF = 3, IMG_FMT_WEBP = 4, IMG_FMT_BMP = 5, IMG_FMT_ICO = 6 };
enum {
  CMD_CLIP_GET = 1,     // 读取系统剪贴板纯文本
  CMD_CLIP_SET = 2,     // 写入系统剪贴板纯文本
  CMD_MENU = 3,         // 弹出系统原生上下文菜单（NSMenu / TrackPopupMenuEx）
  CMD_OPEN_FILE = 4,    // 系统原生打开文件/目录对话框（NSOpenPanel / IFileOpenDialog）
  CMD_SAVE_FILE = 5,    // 系统原生保存文件对话框（NSSavePanel / IFileSaveDialog）
  CMD_HTTP = 6,         // 跨平台系统原生异步 HTTP/HTTPS 请求
  CMD_FOCUS = 7,        // 编程式输入框焦点控制：arg_a 为目标 K_INPUT 节点 ID（0 = 收起焦点 blur）
  CMD_TITLE = 8,        // 动态更新原生窗口标题：payload 为 UTF-8 标题字符串
  CMD_RECT = 9,         // 查询节点在当前视口中的滚动后实际包围盒：arg_a 为节点 ID，EV_REPLY 回传 "x,y,w,h"
  CMD_HTTP_STREAM = 10, // 跨平台流式 HTTP/HTTPS 请求（ReadableStream / SSE / NDJSON，经 EV_HTTP_STREAM 实时推送分块）
  CMD_HTTP_ABORT = 11,  // 立即中止正在传输的 CMD_HTTP / CMD_HTTP_STREAM 底层连接：arg_a 为目标 req_id
  CMD_MODAL = 12,       // 设定当前模态焦点陷阱与读屏隔离根节点：arg_a 为模态容器节点 ID（0 = 解除模态锁定）
  CMD_TRAY = 13,        // 系统状态栏托盘图标与菜单：arg_a 为 TRAY_* 标记（0=移除），payload 首行 "title\ttooltip"，后续行菜单项
  CMD_GLOBAL_KEY = 14,  // 系统级全局唤醒热键：arg_a 为槽位 0..64（0=清空全部），arg_b 为 GKEY_REG_BIT | KMOD_*，payload 为标准键名
  CMD_WINDOW = 15,      // 原生窗口几何与显隐控制：arg_a 为 WIN_OP_*，payload 为 "x,y,w,h"（WIN_OP_SET_BOUNDS），EV_REPLY 回传状态
#ifdef KUAW_WITH_EXT
  CMD_EXT = 16,         // 原生 C 扩展插件跨进程管道回退调用（仅在启用 --ext 时开放；默认空壳基底 0 字节增长）
#endif
  CMD_SEL_GET = 17,     // 读取当前活跃静态文本选区 UTF-8 字符串（无选区回 seq=0, ""）
  CMD_SHARE = 18,       // 系统原生分享面板（UIActivityViewController / Intent.ACTION_SEND）：前三行 title/url/files，第 4 行起为正文
  CMD_SHELL = 19,       // 系统安全外链/本地文件/目录打开与高亮定位：arg_a 为 SHELL_OP_*，payload 为 URL 或 UTF-8 路径
  CMD_ALERT = 20,       // 系统原生模态警告/确认框与桌面通知：arg_a 为 ALERT_OP_*，arg_b 为级别，payload 按行分段
  CMD_APP = 21,         // 系统应用级原生能力（Dock 角标/注意弹跳/动态图标/内存与本地音效/顶部菜单栏）：arg_a 为 APP_OP_*
  CMD_WS = 22,          // WebSocket：arg_a 为连接编号，arg_b 低 8 位为 WS_*。不回 EV_REPLY，结果都从 EV_WS 来
  CMD_MAX
};
// OPEN 的 payload：第一行网址，第二行子协议（逗号分开），之后每行一个请求头。TEXT 是原文，BIN 是 Base64。
// CLOSE：arg_b 高 16 位是关闭码（0 = 不带），payload 是原因
enum { WS_OPEN = 0, WS_TEXT = 1, WS_BIN = 2, WS_CLOSE = 3, WS_OP_MAX };
enum { SHELL_OPEN_URL = 0, SHELL_OPEN_PATH = 1, SHELL_REVEAL_PATH = 2 };
enum { ALERT_MODAL = 0, ALERT_NOTIFY = 1 };
enum { ALERT_INFO = 0, ALERT_WARN = 1, ALERT_ERROR = 2 };
enum { APP_OP_BADGE = 0, APP_OP_ATTENTION = 1, APP_OP_ICON = 2, APP_OP_SOUND = 3, APP_OP_MENU = 4, APP_OP_AUTO = 5, APP_OP_MOTION = 6, APP_OP_INTERACT = 7, APP_OP_BACK = 8, APP_OP_MAX };
enum { INTERACT_CURSOR = 1, INTERACT_HOVER = 2, INTERACT_ALL = 3 };
enum { AUTO_GET = 0, AUTO_ON = 1, AUTO_OFF = 2 }; // APP_OP_AUTO（开机自启）的 arg_b
enum { AUTO_FAIL = 0, AUTO_IS_OFF = 1, AUTO_IS_ON = 2, AUTO_IS_BLOCKED = 3 }; // 它的回话 seq。BLOCKED：登记了，但用户在系统设置里关着
#define KSEL_BG 0x3b82f655u
enum { MENU_DISABLED = 1, MENU_CHECKED = 2, MENU_SEP = 4 };
enum { TRAY_ENABLE = 1, TRAY_CLOSE_HIDE = 2 };
enum { TRAY_EV_ACTIVATE = 0, TRAY_EV_MENU = 1, TRAY_EV_CLOSE_HIDE = 2 };
enum { GKEY_MAX_SLOTS = 64, GKEY_REG_BIT = 0x8000u };
enum {
  WIN_OP_GET = 0,            // 查询当前窗口几何与显隐："x,y,w,h,visible,maximized"（w,h 为内容区 DIP 逻辑尺寸）
  WIN_OP_SET_BOUNDS = 1,     // 设置窗口位置与内容区逻辑尺寸：payload 为 "x,y,w,h"（x 或 y 为 nan 表示不移动仅改尺寸）
  WIN_OP_SHOW = 2,           // 显示并激活主窗口（从托盘隐藏或最小化态唤醒）
  WIN_OP_HIDE = 3,           // 隐藏主窗口至后台/托盘（不退出进程）
  WIN_OP_MINIMIZE = 4,       // 最小化主窗口
  WIN_OP_MAXIMIZE = 5,       // 最大化/缩放主窗口
  WIN_OP_RESTORE = 6,        // 从最大化或最小化恢复常规窗口
  WIN_OP_QUIT = 7,           // 忽略 closeToTray 拦截，立即退出宿主进程
  WIN_OP_SET_BACKDROP = 8,   // 窗口背后的系统毛玻璃材质：arg_b 为 WIN_BACKDROP_*。这个系统没有就回 0，不报错
  WIN_OP_CENTER = 9,         // 将主窗口在当前显示器工作区居中，回传最新几何状态
  WIN_OP_ALWAYS_ON_TOP = 10, // 设置窗口置顶状态：arg_b 为 1 置顶，0 取消置顶
  WIN_OP_MIN_SIZE = 11,      // 设置窗口最小内容区逻辑宽高：payload 为 "min_w,min_h"
  WIN_OP_TITLEBAR = 12,      // 窗口标题栏形态：arg_b 为 WIN_TITLEBAR_*（默认 / 沉浸式内嵌红绿灯 / 完全无边框）
  WIN_OP_FULLSCREEN = 13,    // 原生全屏控制：arg_b 为 0=退出全屏, 1=进入全屏, 2=切换全屏
  WIN_OP_START_DRAG = 14,    // 由自定义顶栏指针按下触发操作系统原生窗口拖拽移动
  WIN_OP_MAX
};
enum { WIN_BACKDROP_NONE = 0, WIN_BACKDROP_MICA = 1, WIN_BACKDROP_ACRYLIC = 2, WIN_BACKDROP_TABBED = 3, WIN_BACKDROP_MAX };
enum { WIN_TITLEBAR_DEFAULT = 0, WIN_TITLEBAR_HIDDEN_INSET = 1, WIN_TITLEBAR_FRAMELESS = 2, WIN_TITLEBAR_MAX };
enum {
  AX_AUTO = 0,
  AX_NONE = 1,     // aria-hidden / role="none"：从读屏树中隐藏
  AX_TEXT = 2,     // 静态文本
  AX_BUTTON = 3,   // 按钮或可点击交互控件
  AX_INPUT = 4,    // 文本输入框（含密码子角色）
  AX_IMAGE = 5,    // 带语义标签的矢量图标/图像
  AX_SPLITTER = 6, // 可拖拽分栏器
  AX_MAX
};
#define ACK_FORCE 0xFFFFFFFFu

// ---------- 动画 ----------
// OP_ANIM 的 cfg：0～15 位时长毫秒（最多 60000），16～19 位缓动，20～26 位通道，28～31 位标记。
// 时长和通道都是 0 = 取消，立刻回到样式本来的样子
enum { KEASE_LINEAR = 0, KEASE_EASE_OUT = 1, KEASE_EASE_IN = 2, KEASE_EASE_IN_OUT = 3, KEASE_SPRING = 4, KEASE_MAX };
enum {
  KANIM_OPACITY = 1 << 0, // 0～1，连同子树一起变淡
  KANIM_TX = 1 << 1,      // 水平位移
  KANIM_TY = 1 << 2,      // 垂直位移
  KANIM_SCALE = 1 << 3,   // 以节点中心为准等比缩放，0～100
  KANIM_BG = 1 << 4,      // RGBA，盖过样式里的底色
  KANIM_W = 1 << 5,       // 宽，会触发重排
  KANIM_H = 1 << 6,       // 高，会触发重排
  KANIM_ROTATE = 1 << 7,  // 以节点中心为准顺时针旋转角度（度），纯合成零重排
  KANIM_ALL = 0xff,
  KANIM_GEO = KANIM_W | KANIM_H,
  KANIM_CHANNELS = 8
};
#define KANIM_HOLD_END (1u << 28) // 播完停在终点，直到节点被删或再来一条。离场要用：从播完到业务把节点删掉隔着一次线程往返，不停住会闪回原样
#define KANIM_FROM_CUR (1u << 29) // 起点取此刻的值，忽略帧里的 from。中途反向时接得上，不跳
#define KANIM_FORCE (1u << 30)    // 系统开了"减弱动态效果"也照播
#define KANIM_INERT (1u << 31)    // 节点和子树算已经退场：点击穿过去，读屏、Tab 都跳过
#define KANIM_DLY_LOOP (1u << 30)     // delay 字高位标记：VSync 无限循环（零 JS 线程唤醒）
#define KANIM_DLY_PINGPONG (1u << 31) // delay 字高位标记：循环时奇偶周期首尾往返呼吸（需与 KANIM_DLY_LOOP 同时开启）

// ---------- 内联富文本分段（OP_SPANS）----------
enum {
  KSPAN_FG = 1 << 0,   // 用 g_styles[sid].fg 覆盖文字色
  KSPAN_BG = 1 << 1,   // 用 g_styles[sid].bg 画内联底色块
  KSPAN_BOLD = 1 << 2, // 用 (g_styles[sid].flags & S_BOLD) 覆盖粗体
  KSPAN_MONO = 1 << 3, // 用 (g_styles[sid].flags & S_MONO) 覆盖等宽字体
  KSPAN_ALL = 0x0fu
};
typedef struct {
  uint32_t start, len; // UTF-8 字节起止（start .. start+len），严格递增不重叠
  uint16_t sid;
  uint8_t mask;
} KSpan;

// 样式固定 12 个字（48 字节）。前 9 个字管布局，后 3 个只管颜色。
typedef struct {
  uint32_t flags; // 见下
  float w, h, min_w, min_h, max_w;
  uint32_t pad, margin;    // 各 4×u8：左 | 右<<8 | 上<<16 | 下<<24
  uint32_t gap_font;       // 间距 | 字号<<16
  uint32_t bg, fg, border; // RGBA，最低字节是不透明度
} KStyle;
// 不常用的样式放这里，用到才分配，KStyle 不用变大。没写的那几项从 KStyle 抄过来，所以有这一份时只看它就行
enum {
  KX_MAXH = 1 << 0,   // 1 个字：最大高度
  KX_ASPECT = 1 << 1, // 1：宽高比
  KX_Z = 1 << 2,      // 1：兄弟之间谁盖着谁，int32（-32768～32767）
  KX_SHADOW = 1 << 3, // 4：右移、下移、模糊半径、颜色
  KX_BORDER = 1 << 4, // 4：左右上下的边框粗细
  KX_RADIUS = 1 << 5, // 4：左上、右上、右下、左下的圆角
  KX_PAD = 1 << 6,    // 4：左右上下内边距，不受 255 限制
  KX_MARGIN = 1 << 7, // 4：左右上下外边距，可以是负数
  KX_POS = 1 << 8,    // 4：离左右上下多远，NaN = 没写
  KX_ABS = 1 << 9,    // 0：脱离排版，按 KX_POS 摆在父节点里
  KX_ALL = (1 << 10) - 1,
};
typedef struct {
  uint32_t mask;
  float max_h, aspect;
  int32_t z;
  float shadow[3];
  uint32_t shadow_color;
  float bw[4], rad[4], pad[4], margin[4], pos[4];
} KStyleMore;
enum {
  S_ROW = 1,
  S_WRAP = 2, // 盒子：放不下就换行排；文字：定宽时允许折行
  S_GROW = 4,
  S_JUSTIFY = 3, // 位移，3 位：0 start 1 center 2 end 3 between 4 around 5 evenly
  S_ALIGN = 6,   // 位移，3 位：0 stretch 1 start 2 center 3 end
  S_BOLD = 1 << 9,
  S_ELLIPSIS = 1 << 10, // 单行，放不下显示省略号
  S_TEXT_ALIGN = 11,    // 位移，2 位：0 默认（按钮居中/其余靠左）1 center 2 right 3 left
  S_MONO = 1 << 13,     // 等宽字体（font-mono / mono）
  S_BORDER = 16,        // 位移，8 位：边框粗细
  S_RADIUS = 24         // 位移，8 位：圆角
};
enum { KTA_AUTO = 0, KTA_CENTER = 1, KTA_RIGHT = 2, KTA_LEFT = 3 };
#define KSTYLE_WORDS 12
#define KSTYLE_LAYOUT_BYTES 36

typedef struct {
  uint8_t op;
  float p[6];
} SvgCmd;
typedef struct Svg {
  float vx, vy, vw, vh, sw;
  uint32_t mode, ncmd;
  SvgCmd *cmds;
} Svg;

typedef struct Img {
  uint8_t *data;
  uint32_t size, rev;
  uint16_t nat_w, nat_h;
  uint8_t fmt, fit;
} Img;

typedef union {
  float f;
  uint32_t u;
} KAnimVal;
typedef struct KAnim {
  uint64_t t0; // 0 = 还没走过第一步
  uint32_t seq, delay_ms, at;
  uint16_t dur_ms;
  uint8_t ease, mask;
  bool active, hold, inert, loop, pingpong; // active = 还在动；播完停在终点的不算
  KAnimVal from[KANIM_CHANNELS], to[KANIM_CHANNELS], cur[KANIM_CHANNELS];
} KAnim;

typedef struct VList VList;
typedef struct Scroll Scroll;
typedef struct Split Split;
typedef struct {
  uint8_t used, kind, hot, role, damaged, out; // out：里面有东西伸到框外（或者在动，可能伸出去）。点击时先看它，免得每次移动鼠标都走一遍整棵树
  uint16_t flags, sid, hsid;
  uint32_t parent, first, last, next, prev, seq, idx;
  char *text, *hint, *aria;
  uint32_t len, hlen, alen;
  float tw, th, x, y, w, h; // tw < 0 表示文字还没量过
  void *yg, *view;          // view 归平台层
  VList *vl;
  Scroll *sc;
  Split *sp;
  Svg *svg;
  Img *img;
  KAnim *anim;  // 没有动画的节点是 NULL，不占内存
  KSpan *spans; // 内联富文本分段表；普通文字是 NULL
  uint32_t nspan;
  uint16_t psid, tr;
} Node;
struct VList {
  uint32_t total;
  float rowh, scroll;
  uint32_t first, count;                            // 视口里的行
  uint32_t bp, base, nslot, maxslot, cols, rowcap; // 以下只有数据表用
  char **row;
  int32_t *held;
};
struct Scroll {
  float scroll, content_h, last_w;
  void *yg; // 内部内容排版根（宽度受视口约束，高度不限，防止纵向子项被压缩）
};
struct Split {
  float size, min_a, min_b, actual;
  bool dirty;
};
typedef struct {
  uint64_t stamp;
  uint32_t cpu_ns, wall_ns, ops, bytes, measured;
  double decode_ms, layout_ms, draw_ms;
  bool laid;
} FrameInfo;

// 细粒度脏矩形集合（最多保留 4 个互不重叠的裁剪子矩形；超过时自动合并面积膨胀最小的一对）
#define KDAMAGE_MAX 4
typedef struct {
  uint32_t count;
  bool full;
  float rects[KDAMAGE_MAX][4]; // 每项 {x, y, w, h}（窗口/文档逻辑坐标，已对齐物理整像素网格）
  float bounds[4];             // 全部脏矩形的外包并集 {x, y, w, h}
} KDamage;

// 跨平台统一无障碍节点投影（macOS VoiceOver、Windows UIA/IAccessible 与 kuaw-headless 共用）
typedef struct {
  uint32_t id, role;
  bool focused, pass, multi;
  float x, y, w, h;
  char *label, *value, *hint;
} AxItem;

// 零编译器秒级封包（kuaw pack）内嵌载荷头（128 字节）
typedef struct {
  uint32_t magic0, magic1, js_off, js_len;
  uint16_t width, meta_len; // meta 紧跟在 JS 和它结尾的 0 后面。以前 width 占满 4 字节，高两字节总是 0，所以旧包照样能读
  uint32_t height;
  char title[104];
} KuawPackFooter;
typedef struct {
  char *js;
  size_t js_len;
  int width, height;
  char title[104];
  char meta[512]; // 见 launch_begin
} PackInfo;

// RFC 9112 增量流式 chunked 解码器状态机（任意粒度字节块输入，零等待即刻回调数据块）
typedef void (*KuawChunkCb)(const char *data, size_t len, void *ud);
typedef struct {
  uint8_t state, hex_digits;
  size_t chunk_rem, total_out;
} KuawChunkDecoder;

// ---------- 窗口 ----------
// 所有窗口的节点都在同一个 g_nodes 里，样式表也只有一张；每个窗口各有自己的尺寸、缩放、脏区、模态层和输入框，就是这个结构。
// 带坐标的函数（core_layout、core_hit、core_paint……）和 g_field、g_surface 说的都是“当前窗口” g_kw。
// 平台收到某个窗口的事件，要先 core_win_use 切过去；忘了切，点击会落到别的窗口里。只有主窗口时不用管，它一直是当前窗口
typedef struct {
  uint32_t root;             // 1 = 主窗口，其余是 K_WINDOW 节点；0 = 节点已经删了，等着关
  uint32_t field, surface, modal;
  float w, h, scale, pad[4]; // 上次排版的大小、缩放、安全区
  float vp[7];               // 上次告诉业务的大小、缩放、安全区
  void *cfg;                 // YGConfigRef。缩放不同，对齐物理像素的格子就不同，不能共用
  float dmg[KDAMAGE_MAX][4]; // {x0, y0, x1, y1}，两两不相交
  uint32_t dmg_n, dmg_bg, *dirty, dirty_n, dirty_cap;
  bool dmg_full, veiled;
  uint8_t dressed_mode;
  uint16_t dressed;
  KStyle dress;              // 输入框控件现在穿的样式，换主题或切密码、多行之后要跟着换
  bool attached, opened, changed, resize; // resize：业务改了宽高。只改标题时不能动大小，用户可能自己拖过
  float want_w, want_h, min_w, min_h; // 业务要的大小，0 = 不指定
  char *title;
  void *plat;                         // 平台自己的那份：系统窗口、画布、输入框控件
} KWin;
enum { KWIN_MAX = 64, KWIN_NONE = 0xffffffffu };
extern KWin *g_kw;
extern uint32_t g_win_n;                // 有几个窗口，1 = 只有主窗口
KWin *core_win_at(uint32_t win);        // 第几个窗口，0 是主窗口；NULL = 没有
uint32_t core_win(void);                // 当前窗口是第几个
bool core_win_use(uint32_t win);        // 切过去；false = 没有这个窗口，这时当前窗口不变
uint32_t core_win_of(uint32_t id);      // 节点在哪个窗口；KWIN_NONE = 还没挂上
KWin *core_goto(uint32_t id);           // 切到节点所在的窗口，返回原来那个。用完把 g_kw 还原回去
void core_win_active(uint32_t win);     // 系统把键盘焦点给了这个窗口
// 临时切到第 win 个窗口（没有这个窗口就不切），出了作用域自动切回来。中间可能收帧、关窗口，所以记编号不记指针
static inline void core_win_back(uint32_t *was) { if (!core_win_use(*was)) core_win_use(0); }
#define IN_WIN(win) __attribute__((cleanup(core_win_back), unused)) uint32_t was_win_ = core_win(); core_win_use(win)
// 挨个切到每个开着的窗口。前面先写 IN_WIN(core_win())，走完才切得回来
#define EACH_WIN(i) for (uint32_t i = 0; i < (g_win_n > 1 ? (uint32_t)KWIN_MAX : 1u); i++) if (core_win_use(i) && (!i || g_kw->opened))

// ---------- 内核 ----------
extern Node *g_nodes; // 1 号节点是根，永远在
extern KStyle *g_styles;
extern KStyleMore **g_mores; // 和 g_styles 同下标，绝大多数是 NULL
extern uint32_t g_cap, g_live, g_measured, g_nstyle, g_nbp, g_hot_leaf, g_down_node; // g_nstyle、g_nbp：样式、蓝图的最大编号 + 1
extern bool g_touch_press;
uint64_t kuaw_now(void), kuaw_cpu(void);
const char *core_apply(const uint8_t *b, size_t n, FrameInfo *fi); // 返回 NULL 表示成功，否则是拒收原因
#ifdef KUAW_WITH_EXT
// 正在执行一帧。扩展在“节点没了”这类回调里会调 run_on_main，这时宿主不能顺手把后面排队的帧也执行掉：
// 前端已经在那些帧里复用了刚回收的节点编号，而这一帧还没删完，编号会撞上，整帧被拒收
bool core_applying(void);
#endif
bool core_layout(float w, float h);                                // 排当前窗口，返回是否真的重排过
void core_reset(void);
void core_scale(float s);                                                     // 1 个布局单位 = 几个物理像素
bool core_scroll(uint32_t list, float to);                                    // 主线程直接滚（支持 K_VLIST 与 K_SCROLL）
float core_scroll_pos(uint32_t id);                                           // 当前滚动偏移
bool core_bar_geom(uint32_t id, float *total_h, float *view_h, float *scroll_y, float thumb[4], bool *active);
int core_cursor(float x, float y);                                            // 当前位置应显示的系统鼠标指针
void core_set_interact(uint32_t mask);                                        // 设定默认交互反馈掩码（INTERACT_*，默认 INTERACT_ALL）
uint32_t core_interact(void);                                                 // 读取当前默认交互反馈掩码
bool core_can_window_drag(float x, float y);                                  // 顶栏命中点是否为空白可拖拽窗口背景（排除一切按钮/标签/输入/拖拽手柄）
bool core_pointer_move(float x, float y, bool *need_layout);                  // 处理拖拽（滚动条/分栏）与悬停链；返回是否需重画
int core_pointer_down(float x, float y, uint32_t *out_id, bool *need_layout); // 处理按下（滚动条/分栏/输入框/按钮）
void core_pointer_up(float x, float y);                                       // 处理松开
void core_pointer_leave(void);                                                // 鼠标移出窗口
bool core_wheel(float x, float y, float dy);                                  // 滚轮滚动（内层到底自动向父级冒泡）
bool core_context(float x, float y);                                          // 右键或长按菜单事件（支持冒泡与表格行）
bool core_drag_cancel(void);                                                  // 取消正在进行的 NF_LAZY 拖动，没有就返回 false
bool core_dragging(void);                                                     // 是否正在拖拽滚动条或分栏条
void core_safe_insets(float top, float right, float bottom, float left);      // 移动端刘海/灵动岛/底部手势条安全区内边距（零业务代码改动）
#if KUAW_MOBILE_CAP
void core_keyboard_inset(float kb_h);                                         // 移动端软键盘遮挡高度（DIP）：驱动视口上报与聚焦输入框自动避让滚动
float core_keyboard_height(void);                                             // 当前生效的移动端软键盘遮挡高度（DIP）
bool core_ensure_field_visible(void);                                         // 软键盘展开时自动滚动祖先 ScrollView 使活跃 K_INPUT 保持在键盘上方 12 DIP
void core_lifecycle(uint32_t state);                                          // 派发应用前后台与内存告警生命周期 EV_LIFECYCLE（进后台自动取消未闭合触屏手势）
#endif
int core_touch_down(float x, float y, uint64_t t_ns, uint32_t *out_id);       // 触屏按下（自动区分轻点、分栏拖拽、列表滑动与急停惯性）
bool core_touch_move(float x, float y, uint64_t t_ns, bool *need_layout);     // 触屏移动（超过阈值自动切入 1:1 跟手滚动并支持嵌套冒泡）
bool core_touch_up(float x, float y, uint64_t t_ns);                          // 触屏抬起；返回 true 表示进入惯性滑行（需驱动 core_fling_tick）
void core_touch_cancel(void);                                                 // 系统手势打断触屏
bool core_fling_tick(uint64_t t_ns);                                          // 60/120Hz 帧率无关指数衰减惯性滑行步进；返回 true 表示仍在滑行
bool core_flinging(void);                                                     // 当前是否处于触屏惯性滑行中
void core_set_mods(uint32_t mods);                                            // 同步当前指针点击时的修饰键掩码（KMOD_*），随 EV_PRESS/EV_ROW 上报
uint32_t core_mods(void);                                                     // 读取当前指针修饰键掩码
uint32_t core_hit(float x, float y, uint32_t *list);                          // 最里面的、能点的节点或输入框
void core_press(uint32_t id);                                                 // 点中了 id：告诉业务
uint32_t core_row(uint32_t id, uint32_t *row);                                // id 在数据表的某一行里：返回表，row 是行号
int core_blank(uint32_t list);                                                // 视口里有几行还没有内容（白屏行数）
bool core_box(uint32_t id, float box[4], float clip[4]);                      // 此刻画在哪 {x,y,w,h}，算上滚动和动画；false = 不在树上或被隐藏
bool core_rest_box(uint32_t id, float box[4], float clip[4]);                 // 同上，但不算动画：动画落定之后在哪
bool core_paint_box(uint32_t id, float box[4], float clip[4]);                // 同 core_box，再包上伸到节点外面的子节点。重画区域要用它，否则会留下残影
void core_damage_all(void);                                                   // 标记整窗脏区（首次布局、视口缩放、页面底色切换）
void core_damage_node(uint32_t id);                                           // 记录节点变更前后的裁剪包围盒到细粒度脏区累加器
typedef struct {
  float x, y, w, h, rad, bw; // 圆角、边框粗细
  uint32_t bg, line;         // 底色、边框色，已经乘过不透明度
} KBox;
// 平台的画笔。g 原样传回；坐标都是当前坐标系的；颜色都已经乘过不透明度。成对的 push / pop 一定配平
typedef struct {
  void (*box)(void *g, const KBox *b);
  void (*text)(void *g, uint32_t id, const float in[4], const char *s, uint32_t n, uint32_t fg, int align, float al); // al 只给富文本分段自己的颜色用
  void (*svg)(void *g, uint32_t id, float ox, float oy, float k, float lw, uint32_t rgba);                            // 图标坐标乘 k 再加 (ox, oy)；lw 是放大之后的线宽
  void (*image)(void *g, uint32_t id, const float in[4], float rad, float al);
  void (*path)(void *g, const SvgCmd *c, uint32_t n, uint32_t rgba); // 按奇偶规则填色。阴影、单边边框、四角不同的圆角都由 paint.c 拆成路径
  void (*push_clip)(void *g, const float r[4], float scroll, bool scroller); // 裁到 r，再往上挪 scroll。scroller：这是滚动区，不是动画里收拢的面板
  void (*pop_clip)(void *g);
  void (*push_xform)(void *g, const float m[5], float rot); // m 同 core_anim_xform，rot 是顺时针弧度
  void (*pop_xform)(void *g, float rot);
  bool touch; // 触屏：没有悬停，按下就变色
} KPaintOps;
enum { KPAINT_MAX_PUSH = 256 }; // push 同时套着的层数不会超过它，画笔可以拿它当数组长度
void core_paint(const KPaintOps *o, void *g, const float seen[4], uint32_t editing); // 从根画起。seen：要画的范围 {左, 上, 右, 下}；editing：文字正由系统输入框显示的节点，0 = 没有
uint32_t core_page_bg(void);                                                         // 页面底色，不透明：根是透明的就取第一个有颜色的子节点，都没有就是白
bool core_peek_damage(float vp_w, float vp_h, KDamage *out);                  // 结算并预览当前累积脏矩形（不清空累加器）
bool core_take_damage(float vp_w, float vp_h, KDamage *out);                  // 结算并取出当前累积脏矩形（同时清空累加器）；返回 false 表示无脏区
bool core_single(const Node *n);                                              // 这段文字是不是只排一行
void core_inner(const Node *n, float *x, float *y, float *w, float *h);       // 去掉边框和内边距后的内容区
uint32_t core_next_field(uint32_t from, bool back);                           // Tab 顺序 = 树的顺序
bool core_key(const char *key, uint32_t mods);                                // 统一键盘焦点环、输入法安全回车/Esc 与快捷键派发
char *core_mask_alloc(const char *s, uint32_t len, const char *glyph, uint32_t *out_len); // 按 UTF-8 码点数生成密码掩码串（调用方 free）
Svg *svg_compile(const char *src, uint32_t len, uint32_t mode, float vw, float vh, float sw); // 编译 SVG 路径或 <svg> 片段为三次贝塞尔指令流
void svg_free(Svg *sv);
uint8_t kuaw_image_sniff(const uint8_t *b, size_t n, uint16_t *w_out, uint16_t *h_out);       // 嗅探 PNG/JPEG/GIF/WebP/BMP/ICO 固有宽高
bool kuaw_base64_decode(const char *src, size_t len, uint8_t **out_buf, uint32_t *out_len);   // RFC 4648 Base64 解码（调用方 free）
Img *image_load(const char *src, uint32_t len, uint8_t fit, float fb_w, float fb_h, uint32_t prev_rev); // 加载本地路径或 data: 图像字节
void image_free(Img *im);
void core_image_fit_rect(uint8_t fit, float box_w, float box_h, float nat_w, float nat_h, float dst[4]); // 计算 contain/cover/fill 绘制矩形
bool core_anim_tick(uint64_t now_ns, bool *need_layout);  // 所有动画走一步。返回 false = 全播完了，宿主该停掉帧时钟；need_layout 只会被置 true
bool core_animating(void);                                // 有没有还在动的
void core_set_reduce_motion(bool on);                     // 系统的"减弱动态效果"。开着时动画直接到终点，照样通知播完
bool core_reduce_motion(void);
void core_set_trans_ms(uint16_t ms);                      // 悬停/按压色彩平滑过渡时长（毫秒，默认 120；0 = 关闭即刻切换）
uint16_t core_trans_ms(void);
void core_paint_colors(const Node *n, const KStyle *s, uint32_t *bg, uint32_t *fg, uint32_t *bd);
float core_ease(uint32_t kind, float u);                  // 缓动曲线。packages/runtime/src/anim.ts 里有一份同样的，要一起改
bool core_node_visual_state(uint32_t id, float *alpha, float *tx, float *ty, float *scale); // 自己和祖先的动画叠在一起；false = 都没有动画
bool core_anim_xform(const Node *n, float m[5]);          // 画这个节点之前要套的变形 {中心x, 中心y, 位移x, 位移y, 缩放}；false = 不用
float core_anim_rot(const Node *n);                       // 节点当前绕中心顺时针旋转弧度（0 = 不旋转）
bool core_anim_unmap(const Node *n, float *x, float *y);  // 把画面上的点换回这个节点排版时的坐标；false = 缩没了，点不到
bool core_inert(uint32_t id);                             // 自己或祖先正在退场
bool core_span_clip(const Node *n, const KSpan *sp, uint32_t *start_out, uint32_t *end_out); // 校验并裁剪分段到当前 UTF-8 码点边界；越界或落在续字节返回 false
void core_span_resolve(const Node *n, const KSpan *sp, uint32_t *fg, uint32_t *bg, bool *bold, bool *mono); // 合并外层样式与分段覆盖属性
double kuaw_strtod(const char *s, char **end);                          // 同 strtod，但不受系统区域影响（见 num.c）
uint32_t kuaw_parse_nums(const char *s, float *out, uint32_t n);       // 读逗号隔开的一串数，返回读到几个
uint32_t kuaw_fmt_nums(char *buf, size_t cap, const char *pat, const float *v); // 按样子写数字，"1,2" 就是一位小数、逗号、两位小数；返回字节数，放不下返回 0
uint32_t core_u8_advance_u16(const char *s, uint32_t n, uint32_t from_b, uint32_t to_b); // 计算 UTF-8 区间 [from_b, to_b) 对应的 UTF-16 码元增量（Emoji 4 字节记 2）
uint32_t core_u8_snap(const char *s, uint32_t n, uint32_t off);        // 夹紧并回退到合法 UTF-8 码点起始字节边界（0..n）
uint32_t core_u16_to_u8(const char *s, uint32_t n, uint32_t u16_off);  // 将 UTF-16 码元偏移反查为合法 UTF-8 字节边界（0..n）
bool core_is_selectable(uint32_t id);                                  // 节点是否为当前可划词选中的可见 K_TEXT（支持祖先 NF_SELECT 继承）
bool core_selection_range(uint32_t id, uint32_t *lo_out, uint32_t *hi_out); // 读取节点当前非空静态文本选区字节区间 [lo, hi)
const char *core_selected_text(uint32_t *len_out, uint32_t *id_out);   // 读取全局活跃静态文本选区指针与字节长度（无选区回 ""）
void core_clear_selection(void);                                       // 清空活跃静态文本选区并局部标脏原节点
bool core_select_all(uint32_t id);                                     // 全选指定可划词 K_TEXT 节点（0..n->len）
bool core_select_range(uint32_t id, uint32_t anchor, uint32_t focus);  // 设定指定可划词 K_TEXT 节点的 UTF-8 选区
uint32_t core_file_drop(uint32_t phase, float x, float y, const char *paths, uint32_t len); // 派发操作系统外部文件拖入事件 EV_DROP
uint32_t core_modal_root(void);                    // 当前生效的模态焦点陷阱与无障碍隔离根节点 ID（无则 0）
bool core_in_modal_scope(uint32_t id);             // 节点是否处于当前活跃模态层（或其上方浮层）作用域内
uint32_t core_ax_collect(AxItem **out);            // 按可见树序生成统一读屏节点数组（调用方 core_ax_free）
void core_ax_free(AxItem *items, uint32_t n);      // 释放读屏节点数组
bool core_ax_press(uint32_t id);                   // 执行无障碍默认动作（按钮点击 / 输入框获焦）
bool kuaw_inflate(const uint8_t *src, size_t n, uint8_t *dst, size_t want); // 解 deflate，正好解出 want 字节才算成功
char *kuaw_unpack_js(const uint8_t *b, size_t n, size_t *len);              // 解开程序里压缩存放的 JS（调用方 free）；坏了返回 NULL
const PackInfo *pack_load(void);                   // O(1) 读取 kuaw pack 注入到可执行文件内的 JS 包与窗口元数据；无则返回 NULL
void pack_drop_js(void);                           // JS 引擎完成源码编译后释放 PackInfo.js 常驻缓冲，保留窗口元数据
#ifdef KUAW_WITH_EXT
uint32_t pack_extract_plugins(char specs[][1024], uint32_t max_specs); // 解压并按 SHA-256 校验单文件内嵌动态扩展（KUAWEXT1）
#endif
// ---------- 启动（core/launch.c，只有桌面有） ----------
// meta：“应用编号\n单实例(1/0)\n自定义链接，逗号分开”，来自 package.json。空串 = 都没配。
// 返回 false = 已经开着一个，参数交给它了，直接退出。front 在后台线程上调，要自己回主线程把窗口弄到前面；token 是桌面给的激活凭证
bool launch_begin(const char *meta, int ac, char **av, void (*front)(const char *token));
void launch_ready(bool login);                     // 业务起来之后调一次，发第一个 EV_LAUNCH
void launch_release(void);                         // 主动重启或退出前放开单实例锁与收信口，免得拉起的新进程把参数交回正在退出的旧进程后自退
extern void (*g_before_relaunch)(void);            // 重启自己之前调一下，单实例的应用指向上面那个。js.c 不能直接调 launch_release：那会把 launch.c 链进无头宿主，Windows 上多依赖一个 USER32.dll
void launch_say(const char *s, size_t n);          // 发一个 EV_LAUNCH，s 就是 payload
void launch_links(void);                           // 登记自定义链接（只有 Windows 要自己登记）
int launch_auto(int op, char *why, size_t cap);    // 开机自启。op 是 AUTO_*，返回 AUTO_FAIL / AUTO_IS_*
void kuaw_http_chunk_init(KuawChunkDecoder *d);    // 初始化 RFC 9112 增量流式 chunked 状态机
bool kuaw_http_chunk_feed(KuawChunkDecoder *d, const char *src, size_t len, KuawChunkCb cb, void *ud); // 增量喂入字节流并实时回调解码块
bool kuaw_http_chunk_done(const KuawChunkDecoder *d); // chunked 终结块与可选 trailer 是否已完整闭合
size_t kuaw_base64_encode(const uint8_t *src, size_t len, char *dst); // RFC 4648 Base64 编码（dst 至少 ((len+2)/3)*4+1 字节）
bool kuaw_http_decode_chunked(const char *src, size_t len, char **out, size_t *out_len); // RFC 9112 chunked 响应体解码
bool kuaw_http_parse_wire(const char *raw, size_t raw_len, uint32_t *status_out, char **env_out, size_t *env_len_out); // HTTP/1.1 原始响应流解析
void kuaw_http_async(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len);  // 后台线程异步执行 CMD_HTTP 并回调 EV_REPLY
void kuaw_http_stream(uint32_t req_id, uint32_t timeout_ms, const char *s, uint32_t len); // 后台线程流式执行 CMD_HTTP_STREAM 并实时回调 EV_HTTP_STREAM
// 一条 WebSocket 连接的协议部分（RFC 6455），不碰网络：收到的字节喂进来，要发的字节从 out 里取。事件直接用 host_emit 发
typedef struct KuawWs KuawWs;
KuawWs *kuaw_ws_new(uint32_t id, const char *open, uint32_t len); // open 就是 WS_OPEN 的 payload；网址不对返回 NULL
bool kuaw_ws_feed(KuawWs *w, const void *b, size_t n);            // false = 该断开了（out 里剩的先发完）
void kuaw_ws_put(KuawWs *w, uint32_t op, const char *b, size_t n); // op 是 WS_TEXT / WS_BIN（这里是原始字节，不是 Base64）/ WS_CLOSE | 关闭码 << 16
const char *kuaw_ws_out(KuawWs *w, size_t *n);                    // 还没发出去的字节
void kuaw_ws_sent(KuawWs *w, size_t n);                           // 其中前 n 个发出去了
void kuaw_ws_test_open(KuawWs *w);                                // 测试用：跳过握手
void kuaw_ws_end(KuawWs *w, const char *why);                     // 连接断了：发 CLOSE 事件并释放。why 只在没正常关时用
#ifdef __ANDROID__
// 安卓没有公开的 C 语言加密库：让 Java 的 SSLSocket 去连，再和 fd（一对本地套接字的一头）互相转发。连好了返回 NULL，否则是出错说明（调用方 free）。fd 归它关
char *plat_tls_open(const char *host, int port, int fd);
#endif
void kuaw_ws_cmd(uint32_t id, uint32_t arg, const char *s, uint32_t len); // 执行 CMD_WS。只在主线程上调，马上返回
bool kuaw_http_abort(uint32_t target_req_id);      // 立即关闭/中断指定 req_id 的底层 HTTP/HTTPS 套接字或会话句柄

static inline uint16_t active_sid(const Node *n) {
  if (n->psid && g_down_node && (uint32_t)(n - g_nodes) == g_down_node && (n->hot || g_touch_press)) return n->psid;
  return n->hot && n->hsid ? n->hsid : n->sid;
}
static inline const KStyle *style_of(const Node *n) { return &g_styles[active_sid(n)]; }
static inline bool node_inert(const Node *n) { return n->anim && n->anim->inert; }
static inline bool node_gone(const Node *n) { return (n->flags & NF_HIDE) || node_inert(n); } // 藏起来了，或者正在退场
static inline float alpha_of(const Node *n) { return n->anim && (n->anim->mask & KANIM_OPACITY) ? n->anim->cur[0].f : 1.f; }
static inline uint32_t bg_of(const Node *n) {
  if (n->anim && (n->anim->mask & KANIM_BG)) return n->anim->cur[4].u;
  uint32_t bg = 0;
  core_paint_colors(n, style_of(n), &bg, NULL, NULL);
  return bg;
}
static inline bool anim_clips(const Node *n) { return n->anim && (n->anim->mask & KANIM_GEO); } // 正在收拢的面板比内容小，子节点要裁掉，不然会画到下面的内容上
static inline uint32_t fade(uint32_t c, float a) { return a >= 1.f ? c : (c & 0xffffff00u) | (uint32_t)((float)(c & 255u) * a + .5f); }
static inline const KStyleMore *more_of(const Node *n) { return g_mores[active_sid(n)]; }
static inline int text_align_of(const Node *n, const KStyle *s) {
  if (n->kind == K_INPUT) return KTA_LEFT;
  int a = (int)((s->flags >> S_TEXT_ALIGN) & 3u);
  return a ? a : (n->kind == K_BUTTON ? KTA_CENTER : KTA_LEFT);
}
static inline float font_of(const KStyle *s) { uint32_t f = s->gap_font >> 16; return f ? f : 13; }
static inline float border_of(const KStyle *s) { return s->flags >> S_BORDER & 255; }
static inline float radius_of(const KStyle *s) { return s->flags >> S_RADIUS; }
static inline uint32_t hint_color_of(const KStyle *s) { return (s->fg & 0xffffff00u) | (((s->fg & 0xffu) * 115u) / 255u); }
static inline bool is_multi_input(const Node *n) { return n->kind == K_INPUT && (n->flags & NF_MULTI) && !(n->flags & NF_PASS); }
static inline bool is_pass_input(const Node *n) { return n->kind == K_INPUT && (n->flags & NF_PASS); }
// 跨端外链白名单校验：仅放行 https://、http:// 与 mailto:，阻断 javascript: / data: / file: 与命令控制字符注入
static inline bool kuaw_safe_ext_url(const char *s, uint32_t len) {
  if (!s || len < 7u || len > 4096u) return false;
  for (uint32_t i = 0; i < len; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c <= 0x20u || c == 0x7fu || c == '"' || c == '\'' || c == '`') return false;
  }
  char p[8] = {0};
  for (uint32_t i = 0; i < 8u && i < len; i++) p[i] = (s[i] >= 'A' && s[i] <= 'Z') ? (char)(s[i] + 32) : s[i];
  bool https = len > 8u && p[0]=='h' && p[1]=='t' && p[2]=='t' && p[3]=='p' && p[4]=='s' && p[5]==':' && p[6]=='/' && p[7]=='/';
  bool http = len > 7u && p[0]=='h' && p[1]=='t' && p[2]=='t' && p[3]=='p' && p[4]==':' && p[5]=='/' && p[6]=='/';
  bool mail = len > 7u && p[0]=='m' && p[1]=='a' && p[2]=='i' && p[3]=='l' && p[4]=='t' && p[5]=='o' && p[6]==':';
  return https || http || mail;
}

// ---------- 共享原生输入框状态机（core/field.c）----------
// 全窗口按模式（单行 / 多行 / 密码）共享常数个系统输入控件，谁被点中就归谁。版本号、预编辑、收起时机都在公共代码里。
#define g_field (g_kw->field) // 当前窗口里正在编辑的输入框，0 = 没有
// 系统输入控件不能半透明、不能缩放。所在的弹窗正在淡入或缩放时先把它遮住，文字由各端自己画，跟着弹窗一起变；动画落定再露出来
#define g_field_veiled (g_kw->veiled)
static inline bool field_native(uint32_t id) { return id == g_field && !g_field_veiled; } // 这个输入框的文字现在由系统控件显示，不用自己画
void field_text(uint32_t id, const char *s, uint32_t n, uint32_t ack); // 业务写入输入框
void field_hint(uint32_t id);                                          // 占位提示语或输入模式改变时刷新活跃控件
void field_enter(uint32_t id);
void field_leave(bool commit); // commit=false：节点正在被删，不能再往外发事件
void field_changed(void);      // 控件内容变了
void field_sync(void);         // 布局、滚动、缩放、换主题之后调：跟过去，或者收起来

// ---------- 自绘表面 K_SURFACE（core/surface.c）----------
#ifndef KUAW_SURFACE_ABI_DEFINED
#define KUAW_SURFACE_ABI_DEFINED 1
typedef struct KKey {
  const char *name; // 标准键名，同 EV_KEY
  const char *text; // 这一下会打出的字，没有就是 ""
  uint32_t mods;    // KMOD_*
  bool repeat, up;  // 按住连发；松开
} KKey;
enum { SURF_DOWN = 0, SURF_DRAG = 1, SURF_UP = 2, SURF_HOVER = 3 };
// 表面对一次按键的答复：还给应用（发 EV_KEY）；吃掉；是普通打字，交给输入法，上屏的字再走 text
enum { SURF_KEY_APP = 0, SURF_KEY_EATEN = 1, SURF_KEY_TEXT = 2 };
enum { SURF_BOLD = 1, SURF_ITALIC = 2, SURF_UNDERLINE = 4, SURF_STRIKE = 8 };
// 扩展实现的回调，都在界面主线程上调，不用的留 NULL。除 paint 外，坐标都以内容区左上角为原点
typedef struct KSurfaceOps {
  void (*paint)(void *ud, void *g, const float box[4], const float dirty[4], float alpha); // g 交给 plat_surface_* 用；box、dirty 是画布坐标
  void (*resize)(void *ud, float w, float h, float scale);
  int (*key)(void *ud, const KKey *k);                  // 返回 SURF_KEY_*
  void (*text)(void *ud, const char *s, uint32_t n);    // 上屏的字
  void (*preedit)(void *ud, const char *s, uint32_t n); // 正在组的拼音；n = 0 是取消
  bool (*caret)(void *ud, float out[4]);                // 光标在哪，候选窗跟着它
  bool (*pointer)(void *ud, uint32_t phase, uint32_t button, float x, float y, uint32_t mods); // button 0 左 1 右。返回 true：按下时表示这个键归我，移动时表示要重画
  bool (*wheel)(void *ud, float x, float y, float dy, uint32_t mods); // false = 让外层滚
  void (*focus)(void *ud, bool on);
  void (*drop)(void *ud); // 节点没了，之后不会再调任何回调
} KSurfaceOps;
#endif
#ifdef KUAW_WITH_EXT
static inline bool is_surface(const Node *n) { return n->kind == K_SURFACE; }
#define g_surface (g_kw->surface) // 当前窗口里拿着键盘焦点的表面，0 = 没有。和 g_field 不会同时有
bool core_surface_bind(uint32_t id, const KSurfaceOps *ops, void *ud); // ops 为 NULL 是解绑；false = 不是表面节点
void core_surface_focus(uint32_t id);                                  // 0 = 收起焦点
void core_surface_set_cursor(uint32_t id, uint32_t cursor);             // CUR_*
int core_surface_cursor(uint32_t id);
void core_surface_sync(void);                                          // 布局之后调：尺寸变了告诉扩展，藏起来了收焦点
void core_surface_paint(uint32_t id, void *g, const float dirty[4], float alpha);
void core_surface_damage(uint32_t id, const float *r); // 标记内容区里的一块要重画；r 为 NULL 是整块
int core_surface_key(const KKey *k);                   // 发给当前焦点表面，返回 SURF_KEY_*
void core_surface_text(const char *s, uint32_t n);
void core_surface_preedit(const char *s, uint32_t n);
bool core_surface_caret(float out[4]); // 窗口坐标
#else
// 只有原生扩展能绑定表面。没编进扩展的程序里这些全是空的，编译器会把相关分支整个去掉，体积一个字节都不涨（m8 会查）
#define g_surface 0u
static inline bool is_surface(const Node *n) { (void)n; return false; }
static inline void core_surface_focus(uint32_t id) { (void)id; }
static inline int core_surface_cursor(uint32_t id) { (void)id; return CUR_IBEAM; }
static inline void core_surface_sync(void) {}
static inline void core_surface_paint(uint32_t id, void *g, const float dirty[4], float alpha) { (void)id; (void)g; (void)dirty; (void)alpha; }
static inline int core_surface_key(const KKey *k) { (void)k; return SURF_KEY_APP; }
static inline void core_surface_text(const char *s, uint32_t n) { (void)s; (void)n; }
static inline void core_surface_preedit(const char *s, uint32_t n) { (void)s; (void)n; }
static inline bool core_surface_caret(float out[4]) { (void)out; return false; }
#endif

// ---------- 平台层要实现的 ----------
// 表面的画笔，只在 paint 回调里能用。cell_w > 0：第 i 个码点固定画在 x + i × cell_w，字体自己的字宽不算数，每列才对得齐；
// cell_w = 0：整段当一个字画在 x（中文、带肤色的 emoji 这种占两格或由几个码点拼成的）
void plat_surface_fill(void *g, float x, float y, float w, float h, uint32_t rgba);
void plat_surface_text(void *g, float x, float y, const char *s, uint32_t n, float cell_w, float size, uint32_t flags, uint32_t rgba); // y 是格子上沿
void plat_surface_cell(float size, float *w, float *h); // 等宽字体一格多大
#ifdef KUAW_WITH_EXT
void plat_surface_blit(void *g, float x, float y, float w, float h, const uint32_t *argb_premul, uint32_t px_w, uint32_t px_h, uint32_t stride_px, float alpha);
void plat_surface_set_font(const char *family);
uint8_t *plat_clipboard_png(uint32_t *out_len);
bool plat_clipboard_set_png(const uint8_t *png, uint32_t len);
#endif
void plat_frame(void); // 扩展在主线程上改完东西后调：把攒着的重画区域立刻画出来。不调的话要等到下一次点击或按键才会刷新
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h); // maxw <= 0 不限宽
void plat_measure_node(const Node *n, float maxw, float *w, float *h); // 算上等宽字体与内联分段的节点文字测量
uint32_t plat_text_hit(uint32_t id, float local_x, float local_y);     // 给定节点内容区相对坐标，反查最近的 UTF-8 码点字节偏移（0..n->len）
void plat_destroy(uint32_t id); // 节点要没了或几何缓存失效：释放 view，忘掉记着的编号
void plat_damage(uint32_t id);  // 这个节点的内容或样式变了，要重画
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle); // 摆到这里；false = 一点都看不见
void plat_edit_hide(void); // 调的时候 g_field 还在 = 只是遮一下：控件要看不见，但焦点和半截拼音都得留着
void plat_edit_set(const char *s, uint32_t n);  // 程序改内容，不能当成用户输入
char *plat_edit_get(uint32_t *n);               // 返回的内存由调用方 free（换行统一规范化为 '\n'）
bool plat_edit_composing(void);                 // 有没有半截拼音
void plat_edit_end_composition(bool commit);
// 开、改、关 win 号窗口，标题和大小在 core_win_at(win) 里。都在一帧收完之后才调，可以放心发同步消息。关的时候节点已经没了
void plat_win_open(uint32_t win);
void plat_win_change(uint32_t win);
void plat_win_close(uint32_t win);
void plat_cmd(uint32_t req_id, uint32_t cmd, uint32_t a, uint32_t b, const char *s, uint32_t len); // 原生桌面能力调用，完成后发 EV_REPLY

// ---------- 宿主 ----------
void host_submit(const uint8_t *b, size_t n); // 任意线程可调，内部复制一份
void host_emit(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n);
void js_start(const char *path); // path 为 NULL 用内嵌的包
void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n);
#ifdef __cplusplus
}
static_assert(sizeof(KStyle) == KSTYLE_WORDS * 4, "KStyle 必须是 12 个字");
static_assert(sizeof(KuawPackFooter) == 128, "KuawPackFooter 必须是 128 字节");
#else
_Static_assert(sizeof(KStyle) == KSTYLE_WORDS * 4, "KStyle 必须是 12 个字");
_Static_assert(sizeof(KuawPackFooter) == 128, "KuawPackFooter 必须是 128 字节");
#endif
