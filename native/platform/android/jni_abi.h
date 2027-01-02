// Android JNI 标准 C ABI 声明与单帧 DirectByteBuffer 绘制指令流协议：
// - 在 Android NDK 下直接复用系统 <jni.h>；在桌面无 NDK 环境下提供二进制兼容的最小 JNIEnv 函数表定义，
//   便于在 macOS / Linux CI 上直接以 ASan + UBSan 全覆盖编译并单测 android_jni.c 的每一条路径。
// - C 微内核每帧将全部绘制命令编码进一块 DirectByteBuffer，使每帧 JNI 跨界从数千次降至 1 次。
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__ANDROID__) || defined(KUAW_HAVE_JNI_H)
#include <jni.h>
#else
typedef uint8_t jboolean;
typedef int32_t jint;
typedef int64_t jlong;
typedef float jfloat;
typedef void *jobject;
typedef jobject jclass;
typedef jobject jstring;
typedef jobject jfloatArray;
typedef jobject jintArray;
typedef struct _jmethodID *jmethodID;
typedef const struct JNINativeInterface *JNIEnv;
typedef const struct JNIInvokeInterface *JavaVM;

#define JNI_FALSE 0
#define JNI_TRUE 1
#define JNI_OK 0
#define JNI_VERSION_1_6 0x00010006
#define JNIEXPORT __attribute__((visibility("default")))
#define JNICALL

struct JNINativeInterface {
  jclass (*GetObjectClass)(JNIEnv *env, jobject obj);
  jmethodID (*GetMethodID)(JNIEnv *env, jclass clazz, const char *name, const char *sig);
  jobject (*NewGlobalRef)(JNIEnv *env, jobject obj);
  void (*DeleteGlobalRef)(JNIEnv *env, jobject globalRef);
  void (*DeleteLocalRef)(JNIEnv *env, jobject localRef);
  jobject (*NewLocalRef)(JNIEnv *env, jobject ref);
  jboolean (*IsSameObject)(JNIEnv *env, jobject a, jobject b);
  jboolean (*ExceptionCheck)(JNIEnv *env);
  void (*ExceptionClear)(JNIEnv *env);
  jstring (*NewStringUTF)(JNIEnv *env, const char *bytes);
  const char *(*GetStringUTFChars)(JNIEnv *env, jstring str, jboolean *isCopy);
  void (*ReleaseStringUTFChars)(JNIEnv *env, jstring str, const char *utf);
  jfloatArray (*NewFloatArray)(JNIEnv *env, jint length);
  void (*GetFloatArrayRegion)(JNIEnv *env, jfloatArray array, jint start, jint len, jfloat *buf);
  void (*SetFloatArrayRegion)(JNIEnv *env, jfloatArray array, jint start, jint len, const jfloat *buf);
  jintArray (*NewIntArray)(JNIEnv *env, jint length);
  void (*SetIntArrayRegion)(JNIEnv *env, jintArray array, jint start, jint len, const jint *buf);
  void (*CallVoidMethod)(JNIEnv *env, jobject obj, jmethodID methodID, ...);
  jobject (*CallObjectMethod)(JNIEnv *env, jobject obj, jmethodID methodID, ...);
  void *(*GetDirectBufferAddress)(JNIEnv *env, jobject buf);
  jlong (*GetDirectBufferCapacity)(JNIEnv *env, jobject buf);
};
struct JNIInvokeInterface {
  jint (*GetEnv)(JavaVM *vm, void **env, jint version);
  jint (*AttachCurrentThread)(JavaVM *vm, JNIEnv **env, void *args);
  jint (*DetachCurrentThread)(JavaVM *vm);
};
#endif

enum {
  KDL_MAGIC = 0x4C44574Bu, // 'KWDL'
  KDL_VERSION = 3,         // 指令格式变了就加一。KuawView.kt 是拷进业务工程里的，和 .so 不是一个版本时要当场说清楚，而不是画花屏
  KDL_END = 0,
  KDL_CLEAR = 1,     // rgba(u32)
  KDL_RRECT = 2,     // x, y, w, h, rad, bw (6×f32), bg(u32), border(u32)
  KDL_TEXT = 3,      // x, y, w, h, fontSize (5×f32), fg(u32), flags(u32: bit0=bold, bit1=single, bit2=ellipsis, bit3=center, bit4=vcenter, bit5=right, bit6=mono), byteLen(u32), utf8 + 4B pad, spanCount(u32), spanCount×{u16Start, u16End, fg, bg, KDS_*}(5×u32；fg / bg 为 0 = 没设)
  KDL_SVG = 4,       // ox, oy, scale, strokeW (4×f32), fg(u32), mode(u32), ncmd(u32), ncmd×{op(u32), p[6](6×f32)}
  KDL_CLIP_PUSH = 5, // x, y, w, h, scrollY (5×f32)
  KDL_CLIP_POP = 6,  // 无附加字
  KDL_EDIT_SYNC = 7, // visible(u32), nodeId(u32), mode(u32: 低 8 位 0=plain,1=pass,2=multi；bit8=bold，bit9=mono), dirtyText(u32), x,y,w,h,fontSize(5×f32), fg(u32), textLen(u32), hintLen(u32), text+hint+pad
  KDL_IMAGE = 8,     // nodeId(u32), rev(u32), clipX,clipY,clipW,clipH,rad,dstX,dstY,dstW,dstH,alpha(10×f32), hasPayload(u32), [if hasPayload: byteLen(u32)+rawBytes+4B pad]
  KDL_XFORM_PUSH = 9, // cx, cy, tx, ty, scale (5×f32)：以 (cx,cy) 为中心缩放，再平移 (tx,ty)。不透明度已经乘进各条指令的颜色里
  KDL_XFORM_POP = 10, // 无附加字
  KDL_ROTATE_PUSH = 11, // cx, cy, deg (3×f32)：以 (cx,cy) 为中心顺时针旋转 deg 度，配对 KDL_XFORM_POP
  KDL_BLIT_ARGB = 12   // x, y, w, h, alpha (5×f32), pxW(u32), pxH(u32), byteLen(u32) + argbPremulBytes
};

// 分段的字重和字体。"没设"要和"明确设成常规"分得开：外层是粗体时，前者跟着粗，后者要变回来
enum { KDS_BOLD = 1, KDS_MONO = 2, KDS_NORMAL = 4, KDS_SANS = 8 };

enum {
  KAX_MAGIC = 0x5841574Bu // 'KWAX'：TalkBack 虚拟无障碍树单缓冲区魔数
};

#ifndef KUAW_ANDROID_WV_HOST_ABI_DEFINED
#define KUAW_ANDROID_WV_HOST_ABI_DEFINED 1
enum {
  WV_OP_PROBE = 0,
  WV_OP_CREATE = 1,
  WV_OP_DESTROY = 2,
  WV_OP_GEOM = 3,
  WV_OP_LOAD_URL = 4,
  WV_OP_LOAD_HTML = 5,
  WV_OP_RELOAD = 6,
  WV_OP_BACK = 7,
  WV_OP_FORWARD = 8,
  WV_OP_EVAL = 9,
  WV_OP_INSPECT = 10
};
enum {
  WV_EV_MESSAGE = 1,
  WV_EV_LOAD = 2,
  WV_EV_TITLE = 3,
  WV_EV_ERROR = 4
};
enum { WV_HOST_REPLACED = 100 }; // 只在 C 里用：装网页组件的那扇窗换了，原来的都没了，要重建
typedef void (*KuawAndroidWvEventFn)(
  uint32_t wv_id, int ev_kind, const char *s1, const char *s2, bool can_back, bool can_fwd);
typedef void (*KuawAndroidWvEvalCbFn)(
  uint32_t eval_id, bool ok, const char *json_or_err);
typedef struct KuawAndroidWvHostApi {
  void (*set_callbacks)(KuawAndroidWvEventFn on_event, KuawAndroidWvEvalCbFn on_eval);
  char *(*op)(int op_code, uint32_t wv_id, uint32_t aux_id,
              const char *s1, const char *s2, const float geom8[8]);
} KuawAndroidWvHostApi;
#endif

#ifdef __cplusplus
extern "C" {
#endif
size_t kuaw_android_encode_display_list(uint8_t *buf, size_t cap);
size_t kuaw_android_encode_ax(uint8_t *buf, size_t cap);
uint32_t kuaw_android_measure_cache_hits(void);
char *kuaw_android_utf8_to_mutf8(const char *s, size_t n);
char *kuaw_android_mutf8_to_utf8(const char *s, uint32_t *out_len);
/** 当前线程的 JNIEnv，没挂到 ART 上就先挂上，线程退出时自动摘掉。拿不到返回 NULL */
JNIEnv *kuaw_android_env(void);
#ifdef __cplusplus
}
#endif
