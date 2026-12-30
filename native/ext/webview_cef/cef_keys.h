// kuaw 的标准键名 → CEF 要的两种键码：Windows 虚拟键码（三个平台都用它生成 KeyboardEvent.key / code），
// 和 macOS 的硬件键码（macOS 版 Chromium 只认这个，填错的话方向键、回车在网页里没反应）。
#pragma once
#include <ctype.h>
#include <string.h>

typedef struct { const char *name; int vk, mac; } CfKey;
static const CfKey CF_KEYS[] = {
  {"Enter", 13, 36}, {"Tab", 9, 48}, {"Escape", 27, 53}, {"Space", 32, 49}, {"Backspace", 8, 51}, {"Delete", 46, 117},
  {"ArrowLeft", 37, 123}, {"ArrowUp", 38, 126}, {"ArrowRight", 39, 124}, {"ArrowDown", 40, 125},
  {"PageUp", 33, 116}, {"PageDown", 34, 121}, {"End", 35, 119}, {"Home", 36, 115}, {"Insert", 45, 114},
  {"F1", 112, 122}, {"F2", 113, 120}, {"F3", 114, 99}, {"F4", 115, 118}, {"F5", 116, 96}, {"F6", 117, 97},
  {"F7", 118, 98}, {"F8", 119, 100}, {"F9", 120, 101}, {"F10", 121, 109}, {"F11", 122, 103}, {"F12", 123, 111},
};
// 每个键：不按 Shift 的字符、按 Shift 的字符、虚拟键码、macOS 键码
static const struct { char lo, up; int vk, mac; } CF_CHARS[] = {
  {'a', 'A', 65, 0}, {'b', 'B', 66, 11}, {'c', 'C', 67, 8}, {'d', 'D', 68, 2}, {'e', 'E', 69, 14}, {'f', 'F', 70, 3}, {'g', 'G', 71, 5},
  {'h', 'H', 72, 4}, {'i', 'I', 73, 34}, {'j', 'J', 74, 38}, {'k', 'K', 75, 40}, {'l', 'L', 76, 37}, {'m', 'M', 77, 46}, {'n', 'N', 78, 45},
  {'o', 'O', 79, 31}, {'p', 'P', 80, 35}, {'q', 'Q', 81, 12}, {'r', 'R', 82, 15}, {'s', 'S', 83, 1}, {'t', 'T', 84, 17}, {'u', 'U', 85, 32},
  {'v', 'V', 86, 9}, {'w', 'W', 87, 13}, {'x', 'X', 88, 7}, {'y', 'Y', 89, 16}, {'z', 'Z', 90, 6},
  {'0', ')', 48, 29}, {'1', '!', 49, 18}, {'2', '@', 50, 19}, {'3', '#', 51, 20}, {'4', '$', 52, 21}, {'5', '%', 53, 23},
  {'6', '^', 54, 22}, {'7', '&', 55, 26}, {'8', '*', 56, 28}, {'9', '(', 57, 25},
  {';', ':', 186, 41}, {'=', '+', 187, 24}, {',', '<', 188, 43}, {'-', '_', 189, 27}, {'.', '>', 190, 47}, {'/', '?', 191, 44},
  {'`', '~', 192, 50}, {'[', '{', 219, 33}, {'\\', '|', 220, 42}, {']', '}', 221, 30}, {'\'', '"', 222, 39},
};
static bool cf_key_codes(const char *name, int *vk, int *mac, char *plain) {
  *plain = 0;
  for (size_t i = 0; i < sizeof CF_KEYS / sizeof *CF_KEYS; i++)
    if (!strcmp(CF_KEYS[i].name, name)) {
      *vk = CF_KEYS[i].vk;
      *mac = CF_KEYS[i].mac;
      return true;
    }
  if (name[0] && !name[1])
    for (size_t i = 0; i < sizeof CF_CHARS / sizeof *CF_CHARS; i++)
      if (CF_CHARS[i].lo == name[0] || CF_CHARS[i].up == name[0]) {
        *vk = CF_CHARS[i].vk;
        *mac = CF_CHARS[i].mac;
        *plain = CF_CHARS[i].lo;
        return true;
      }
  return false;
}
