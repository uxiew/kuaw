// 流式 UTF-8 编解码与 Unicode East Asian Wide / Emoji 终端列宽判定器。
#pragma once
#include "pty_internal.h"

/**
 * 向流式 UTF-8 解码器喂入 1 个字节（>= 0x80 或前序多字节的续字节）：
 * - 返回 1 表示解码出一个完整码点 *out_cp；
 * - 返回 0 表示需要继续读取后续字节；
 * - 返回 -1 表示非法续字节（调用方回退并按单字节或 U+FFFD 处理）。
 */
static inline int vt_utf8_feed(VtUtf8State *st, uint8_t b, uint32_t *out_cp) {
  if (st->rem == 0) {
    if (b < 0x80) {
      *out_cp = b;
      return 1;
    }
    if ((b & 0xE0u) == 0xC0u) {
      st->cp = b & 0x1Fu;
      if (st->cp < 2u) { *out_cp = 0xFFFDu; return 1; }
      st->rem = 1;
      return 0;
    }
    if ((b & 0xF0u) == 0xE0u) {
      st->cp = b & 0x0Fu;
      st->rem = 2;
      return 0;
    }
    if ((b & 0xF8u) == 0xF0u && b <= 0xF4u) {
      st->cp = b & 0x07u;
      st->rem = 3;
      return 0;
    }
    *out_cp = 0xFFFDu;
    return 1;
  }
  if ((b & 0xC0u) != 0x80u) {
    st->rem = 0;
    st->cp = 0;
    return -1;
  }
  st->cp = (st->cp << 6) | (b & 0x3Fu);
  st->rem--;
  if (st->rem == 0) {
    uint32_t c = st->cp;
    st->cp = 0;
    if (c > 0x10FFFFu || (c >= 0xD800u && c <= 0xDFFFu)) c = 0xFFFDu;
    *out_cp = c;
    return 1;
  }
  return 0;
}

static inline size_t vt_utf8_encode(uint32_t cp, char out[4]) {
  if (cp == 0) cp = ' ';
  if (cp < 0x80u) {
    out[0] = (char)cp;
    return 1;
  }
  if (cp < 0x800u) {
    out[0] = (char)(0xC0u | (cp >> 6));
    out[1] = (char)(0x80u | (cp & 0x3Fu));
    return 2;
  }
  if (cp < 0x10000u) {
    if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
    out[0] = (char)(0xE0u | (cp >> 12));
    out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[2] = (char)(0x80u | (cp & 0x3Fu));
    return 3;
  }
  if (cp > 0x10FFFFu) cp = 0xFFFDu;
  out[0] = (char)(0xF0u | (cp >> 18));
  out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
  out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
  out[3] = (char)(0x80u | (cp & 0x3Fu));
  return 4;
}

static inline int vt_utf16_units(uint32_t cp) {
  return cp > 0xFFFFu ? 2 : 1;
}

/**
 * 终端单元格宽度判定（WCWIDTH 规则）：
 * - 0：零宽组合音标、变体选择符（FE00..FE0F）、ZWJ（200D）；
 * - 2：中日韩统一表意文字、假名、谚文、全角符号与常用 Emoji 块；
 * - 1：ASCII、制表线框（Box Drawing U+2500..U+257F / Block Elements U+2580..U+259F / Braille U+2800..U+28FF）及其他常规字符。
 */
static inline int vt_wcwidth(uint32_t cp) {
  if (cp < 0x20u || (cp >= 0x7Fu && cp < 0xA0u)) return 0;
  if (cp < 0x300u) return 1;
  // 常见零宽组合标记与变体选择符
  if ((cp >= 0x0300u && cp <= 0x036Fu) ||
      (cp >= 0x1AB0u && cp <= 0x1AFFu) ||
      (cp >= 0x1DC0u && cp <= 0x1DFFu) ||
      (cp >= 0x20D0u && cp <= 0x20FFu) ||
      cp == 0x200Bu || cp == 0x200Cu || cp == 0x200Du ||
      (cp >= 0xFE00u && cp <= 0xFE0Fu) ||
      (cp >= 0xFE20u && cp <= 0xFE2Fu) ||
      (cp >= 0xE0100u && cp <= 0xE01EFu)) {
    return 0;
  }
  // 东亚双宽（CJK / Hangul / Kana / Fullwidth / Emoji）
  if ((cp >= 0x1100u && cp <= 0x115Fu) ||
      cp == 0x2329u || cp == 0x232Au ||
      (cp >= 0x231Au && cp <= 0x231Bu) ||
      (cp >= 0x23E9u && cp <= 0x23F3u) ||
      (cp >= 0x25FDu && cp <= 0x25FEu) ||
      (cp >= 0x2614u && cp <= 0x2615u) ||
      (cp >= 0x2648u && cp <= 0x2653u) ||
      cp == 0x267Fu || cp == 0x2693u || cp == 0x26A1u ||
      (cp >= 0x26AAu && cp <= 0x26ABu) ||
      (cp >= 0x2705u && cp <= 0x270Bu) ||
      cp == 0x2728u || cp == 0x274Cu || cp == 0x274Eu ||
      (cp >= 0x2753u && cp <= 0x2755u) ||
      cp == 0x2757u ||
      (cp >= 0x2E80u && cp <= 0x303Eu) ||
      (cp >= 0x3040u && cp <= 0xA4CFu && cp != 0x303Fu) ||
      (cp >= 0xAC00u && cp <= 0xD7A3u) ||
      (cp >= 0xF900u && cp <= 0xFAFFu) ||
      (cp >= 0xFE10u && cp <= 0xFE19u) ||
      (cp >= 0xFE30u && cp <= 0xFE6Fu) ||
      (cp >= 0xFF00u && cp <= 0xFF60u) ||
      (cp >= 0xFFE0u && cp <= 0xFFE6u) ||
      (cp >= 0x1F1E6u && cp <= 0x1F1FFu) ||
      (cp >= 0x1F300u && cp <= 0x1F64Fu) ||
      (cp >= 0x1F680u && cp <= 0x1F6FFu) ||
      (cp >= 0x1F900u && cp <= 0x1FAFFu) ||
      (cp >= 0x20000u && cp <= 0x3FFFDu)) {
    return 2;
  }
  return 1;
}
