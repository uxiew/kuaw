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
