// 不受系统区域影响的数字收发。C 和 JS 之间的坐标都是文本，比如 "12.5,40"。
// 别用 printf("%.1f") / sscanf("%f") / strtod 收发这些数：它们跟着系统区域走，德语、法语里 1.5 写成 1,5，
// 而逗号正好是我们的分隔符，整组坐标会错位。启动时设一次区域也守不住，输入法、WebKitGTK 这些库随时可能改回去。
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE // strtod_l
#endif
#include "kuaw.h"
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <xlocale.h>
#endif

// QuickJS 的 JSON.parse 也走这里（编译时用 -Dstrtod=kuaw_strtod 换进来），所以精度必须和系统的 strtod 一样，不能自己凑
double kuaw_strtod(const char *s, char **end) {
#if defined(__APPLE__)
  return strtod_l(s, end, NULL); // 苹果规定 NULL 就是 C 区域
#elif defined(__ANDROID__)
  return strtod(s, end); // 安卓的 C 库只有一种小数点
#elif defined(_WIN32)
  static _locale_t c;
  if (!c) c = _create_locale(LC_ALL, "C"); // 两个线程同时进来最多多建一份，不影响结果
  return _strtod_l(s, end, c);
#else
  static locale_t c;
  if (!c) c = newlocale(LC_ALL_MASK, "C", (locale_t)0);
  return strtod_l(s, end, c);
#endif
}

// 读 "1,2.5,nan" 这样的一串，返回读到几个。nan 照样算一个：JS 用它表示"这一项不改"
uint32_t kuaw_parse_nums(const char *s, float *out, uint32_t n) {
  uint32_t i = 0;
  while (s && i < n) {
    char *end;
    float v = (float)kuaw_strtod(s, &end);
    if (end == s) break;
    out[i++] = v;
    if (*end != ',') break;
    s = end + 1;
  }
  return i;
}

// 按样子写数字：样子里每个数字字符换成下一个数、保留那么多位小数，其余字符照抄。"1,1,2" 配 {3, 4.5, 1.25} 写出 "3.0,4.5,1.25"。
// 返回写了几个字节；放不下就一个字都不留、返回 0，免得发出去半截坐标
uint32_t kuaw_fmt_nums(char *buf, size_t cap, const char *pat, const float *v) {
  static const double scale[] = {1, 10, 100, 1000, 10000};
  size_t o = 0;
  for (; *pat; pat++) {
    char t[24];
    size_t l = 0;
    if (*pat < '0' || *pat > '4') t[l++] = *pat;
    else {
      uint32_t d = (uint32_t)(*pat - '0');
      double x = *v++;
      if (isnan(x)) {
        memcpy(t, "nan", l = 3);
      } else {
        uint64_t m = (uint64_t)llrint(fmin(fabs(x), 9e14) * scale[d]); // float 乘 1 万在 double 里没有误差，舍入和 printf 完全一样
        char r[24];
        uint32_t k = 0;
        do {
          if (d && k == d) r[k++] = '.';
          r[k++] = (char)('0' + m % 10);
          m /= 10;
        } while (m || k <= d + (d != 0));
        if (x < 0) t[l++] = '-';
        while (k) t[l++] = r[--k];
      }
    }
    if (o + l >= cap) {
      if (cap) buf[0] = 0;
      return 0;
    }
    memcpy(buf + o, t, l);
    o += l;
  }
  if (cap) buf[o] = 0;
  return (uint32_t)o;
}
