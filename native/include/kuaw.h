// 微内核 ABI：二进制帧协议 v1 + 平台层契约。core/ 只认识 Yoga 的 C 接口，不认识任何操作系统的界面库；
// plat_* 由各平台实现，host_* 由宿主实现。
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// ---------- 协议 v1 ----------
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
  OP_DEFBP,      // bp, n, n×{kind, parent, sid|flags<<16, slots, off, len}。定义后不可改：在用它的表按旧列数读数据
  OP_INST,       // bp, base, parent, before, 按节点顺序：有文字槽的 {off,len}，有样式槽的 {sid|flags<<16}
  OP_STAMP,      // 起点低位, 起点高位, 业务线程 CPU 纳秒, 业务墙钟纳秒（只用于测量）
  OP_VLIST,      // id, 总行数, 行高（对数据表重发可以增减行数）
  OP_INDEX,      // id, 行号（父节点必须是虚拟列表）
  OP_VDATA,      // id, bp, 起始编号, 槽位上限 —— 数据归 C 管，槽位按视口高度由 C 自己建
  OP_ROWS,       // id, 起始行, 行数, 列数, 行数×{行 sid, 列数×{off, len, 单元格 sid}}；sid 为 0 用蓝图里的
  OP_SCROLL,     // id, 滚到的位置 f32（超出会被夹到末尾）
  OP_MAX
};
enum { K_BOX, K_TEXT, K_BUTTON, K_INPUT, K_VLIST };
enum { NF_CLICK = 1, NF_HIDE = 2 };                // 节点标记：可点、隐藏（v-show）
enum { BP_TEXT = 1, BP_STYLE = 2, BP_STATIC = 4 }; // 蓝图节点的槽
enum { EV_PRESS = 1, EV_INPUT, EV_RANGE, EV_ROW, EV_BLOCK = 91, EV_MEM = 92, EV_TEST = 93 };
#define ACK_FORCE 0xFFFFFFFFu

// 样式固定 12 个字（48 字节）。前 9 个字管布局，后 3 个只管颜色。
typedef struct {
  uint32_t flags; // 见下
  float w, h, min_w, min_h, max_w;
  uint32_t pad, margin;    // 各 4×u8：左 | 右<<8 | 上<<16 | 下<<24
  uint32_t gap_font;       // 间距 | 字号<<16
  uint32_t bg, fg, border; // RGBA，最低字节是不透明度
} KStyle;
enum {
  S_ROW = 1,
  S_WRAP = 2, // 盒子：放不下就换行排；文字：定宽时允许折行
  S_GROW = 4,
  S_JUSTIFY = 3, // 位移，3 位：0 start 1 center 2 end 3 between 4 around 5 evenly
  S_ALIGN = 6,   // 位移，3 位：0 stretch 1 start 2 center 3 end
  S_BOLD = 1 << 9,
  S_ELLIPSIS = 1 << 10, // 单行，放不下显示省略号
  S_BORDER = 16,        // 位移，8 位：边框粗细
  S_RADIUS = 24         // 位移，8 位：圆角
};
#define KSTYLE_WORDS 12
#define KSTYLE_LAYOUT_BYTES 36

typedef struct VList VList;
typedef struct {
  uint8_t used, kind, flags;
  uint16_t sid;
  uint32_t parent, first, last, next, prev, seq, idx;
  char *text;
  uint32_t len;
  float tw, th, x, y, w, h; // tw < 0 表示文字还没量过
  void *yg, *view;          // view 归平台层
  VList *vl;
} Node;
struct VList {
  uint32_t total;
  float rowh, scroll;
  uint32_t first, count;                            // 视口里的行
  uint32_t bp, base, nslot, maxslot, cols, rowcap; // 以下只有数据表用
  char **row;
  int32_t *held;
};
typedef struct {
  uint64_t stamp;
  uint32_t cpu_ns, wall_ns, ops, bytes, measured;
  double decode_ms, layout_ms, draw_ms;
  bool laid;
} FrameInfo;

// ---------- 内核 ----------
extern Node *g_nodes; // 1 号节点是根，永远在
extern KStyle *g_styles;
extern uint32_t g_cap, g_live, g_measured, g_nstyle;
uint64_t kuaw_now(void), kuaw_cpu(void);
const char *core_apply(const uint8_t *b, size_t n, FrameInfo *fi); // 返回 NULL 表示成功，否则是拒收原因
bool core_layout(float w, float h);                                // 返回是否真的重排过
void core_reset(void);
void core_scale(float s);                                                     // 1 个布局单位 = 几个物理像素
bool core_scroll(uint32_t list, float to);                                    // 主线程直接滚，不等业务
uint32_t core_hit(float x, float y, uint32_t *list);                          // 最里面的、能点的节点或输入框
void core_press(uint32_t id);                                                 // 点中了 id：告诉业务
uint32_t core_row(uint32_t id, uint32_t *row);                                // id 在数据表的某一行里：返回表，row 是行号
int core_blank(uint32_t list);                                                // 视口里有几行还没有内容（白屏行数）
bool core_box(uint32_t id, float box[4], float clip[4]);                      // 滚动后的实际位置 {x,y,w,h}；false = 不在树上或被隐藏
bool core_single(const Node *n);                                              // 这段文字是不是只排一行
void core_inner(const Node *n, float *x, float *y, float *w, float *h);       // 去掉边框和内边距后的内容区
uint32_t core_next_field(uint32_t from, bool back);                           // Tab 顺序 = 树的顺序
static inline const KStyle *style_of(const Node *n) { return &g_styles[n->sid]; }
static inline float font_of(const KStyle *s) { uint32_t f = s->gap_font >> 16; return f ? f : 13; }
static inline float border_of(const KStyle *s) { return s->flags >> S_BORDER & 255; }
static inline float radius_of(const KStyle *s) { return s->flags >> S_RADIUS; }

// ---------- 唯一的原生输入框（core/field.c）----------
// 全窗口只有一个系统输入控件，谁被点中就归谁。版本号、预编辑、收起时机都在公共代码里，两个平台走同一套逻辑。
extern uint32_t g_field; // 正在编辑的输入框，0 = 没有
void field_text(uint32_t id, const char *s, uint32_t n, uint32_t ack); // 业务写入输入框
void field_enter(uint32_t id);
void field_leave(bool commit); // commit=false：节点正在被删，不能再往外发事件
void field_changed(void);      // 控件内容变了
void field_sync(void);         // 布局、滚动、缩放、换主题之后调：跟过去，或者收起来

// ---------- 平台层要实现的 ----------
void plat_measure(const char *s, uint32_t n, float size, bool bold, float maxw, float *w, float *h); // maxw <= 0 不限宽
void plat_destroy(uint32_t id); // 节点要没了：释放 view，忘掉记着的编号
void plat_damage(uint32_t id);  // 这个节点的内容或样式变了，要重画
bool plat_edit_show(uint32_t id, const float box[4], const float clip[4], bool restyle); // 摆到这里；false = 一点都看不见
void plat_edit_hide(void);
void plat_edit_set(const char *s, uint32_t n);  // 程序改内容，不能当成用户输入
char *plat_edit_get(uint32_t *n);               // 返回的内存由调用方 free
bool plat_edit_composing(void);                 // 有没有半截拼音
void plat_edit_end_composition(bool commit);

// ---------- 宿主 ----------
void host_submit(const uint8_t *b, size_t n); // 任意线程可调，内部复制一份
void host_emit(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n);
void js_start(const char *path); // path 为 NULL 用内嵌的包
void js_event(uint32_t kind, uint32_t node, uint32_t seq, const char *s, uint32_t n);
#ifdef __cplusplus
}
static_assert(sizeof(KStyle) == KSTYLE_WORDS * 4, "KStyle 必须是 12 个字");
#else
_Static_assert(sizeof(KStyle) == KSTYLE_WORDS * 4, "KStyle 必须是 12 个字");
#endif
