# Android NDK 原生微内核构建配置（供 Android Gradle externalNativeBuild 或独立 NDK 工具链直接引用）
# 默认启用 -Os 体积优化、函数级死代码裁剪，以及 Android 15–17 强制要求的 16 KB 页大小对齐（max-page-size=16384）。
cmake_minimum_required(VERSION 3.22)
project(kuaw_android LANGUAGES C CXX)

set(KUAW_NATIVE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
if(NOT DEFINED KUAW_BUILD_DIR)
  set(KUAW_BUILD_DIR "/tmp/kuaw-build")
endif()

set(YOGA_ROOT "${KUAW_BUILD_DIR}/src/yoga")
set(QJS_ROOT "${KUAW_BUILD_DIR}/src/quickjs")

file(GLOB_RECURSE YOGA_SRCS "${YOGA_ROOT}/yoga/*.cpp")
set(QJS_SRCS
  "${QJS_ROOT}/quickjs.c"
  "${QJS_ROOT}/libregexp.c"
  "${QJS_ROOT}/libunicode.c"
  "${QJS_ROOT}/dtoa.c"
)

add_library(kuaw SHARED
  "${KUAW_NATIVE_ROOT}/core/core.c"
  "${KUAW_NATIVE_ROOT}/core/damage.c"
  "${KUAW_NATIVE_ROOT}/core/paint.c"
  "${KUAW_NATIVE_ROOT}/core/vlist.c"
  "${KUAW_NATIVE_ROOT}/core/input.c"
  "${KUAW_NATIVE_ROOT}/core/a11y.c"
  "${KUAW_NATIVE_ROOT}/core/field.c"
  "${KUAW_NATIVE_ROOT}/core/surface.c"
  "${KUAW_NATIVE_ROOT}/core/anim.c"
  "${KUAW_NATIVE_ROOT}/core/svg.c"
  "${KUAW_NATIVE_ROOT}/core/image.c"
  "${KUAW_NATIVE_ROOT}/core/inflate.c"
  "${KUAW_NATIVE_ROOT}/core/pack.c"
  "${KUAW_NATIVE_ROOT}/core/http.c"
  "${KUAW_NATIVE_ROOT}/core/ws.c"
  "${KUAW_NATIVE_ROOT}/core/launch.c"
  "${KUAW_NATIVE_ROOT}/core/num.c"
  "${KUAW_NATIVE_ROOT}/js/js_host.c"
  "${KUAW_NATIVE_ROOT}/js/js_qjs.c"
  "${CMAKE_CURRENT_LIST_DIR}/android_jni.c"
  ${YOGA_SRCS}
  ${QJS_SRCS}
)

target_include_directories(kuaw PRIVATE
  "${KUAW_NATIVE_ROOT}/include"
  "${KUAW_NATIVE_ROOT}/js"
  "${CMAKE_CURRENT_LIST_DIR}"
  "${YOGA_ROOT}"
  "${QJS_ROOT}"
)

target_compile_definitions(kuaw PRIVATE _GNU_SOURCE NDEBUG KUAW_MOBILE_HOST=1)
if(DEFINED KUAW_BUNDLE_HDR AND DEFINED KUAW_CONFIG_HDR)
  target_compile_definitions(kuaw PRIVATE
    KUAW_BUNDLE="${KUAW_BUNDLE_HDR}"
    KUAW_CONFIG="${KUAW_CONFIG_HDR}"
  )
endif()

set_target_properties(kuaw PROPERTIES
  C_STANDARD 11
  CXX_STANDARD 20
)

target_compile_options(kuaw PRIVATE
  -Os
  -ffunction-sections
  -fdata-sections
  $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>
)

# Android 15+ (Pixel 9 Pro / Android 17 等设备) 16 KB ELF LOAD 段对齐门禁
if(APPLE)
  target_link_options(kuaw PRIVATE -Wl,-dead_strip)
else()
  target_link_options(kuaw PRIVATE
    -Wl,--gc-sections
    -Wl,-z,max-page-size=16384
    -Wl,-s
  )
endif()

if(ANDROID)
  target_link_libraries(kuaw PRIVATE log m dl)
elseif(APPLE)
  target_link_libraries(kuaw PRIVATE c++)
else()
  target_link_libraries(kuaw PRIVATE pthread m dl)
endif()
