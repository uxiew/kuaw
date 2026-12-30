#pragma once
#include "sidecar_kit.h"
#include <time.h>

// 定时线程：到点了调一次 fire（在定时线程上）。浏览器内核要求“过 N 毫秒再转一圈消息循环”，靠它
static struct {
  ExtMu mu;
  bool started, quit;
  uint64_t due; // 0 = 没有安排
  void (*fire)(void);
#ifdef _WIN32
  CONDITION_VARIABLE cv;
  HANDLE th;
#else
  pthread_cond_t cv;
  pthread_t th;
#endif
} g_tm = {
  .mu = EXT_MU_INIT,
#ifdef _WIN32
  .cv = CONDITION_VARIABLE_INIT,
#else
  .cv = PTHREAD_COND_INITIALIZER,
#endif
};
static void tm_loop(void) {
  ext_mu_lock(&g_tm.mu);
  while (!g_tm.quit) {
    uint64_t now = g_host->now_ns();
    if (g_tm.due && now >= g_tm.due) {
      g_tm.due = 0;
      ext_mu_unlock(&g_tm.mu);
      g_tm.fire();
      ext_mu_lock(&g_tm.mu);
      continue;
    }
    uint64_t ms = g_tm.due ? (g_tm.due - now) / 1000000u + 1u : 60000u;
#ifdef _WIN32
    SleepConditionVariableSRW(&g_tm.cv, &g_tm.mu, (DWORD)ms, 0);
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += (time_t)(ms / 1000u);
    ts.tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) ts.tv_sec++, ts.tv_nsec -= 1000000000L;
    pthread_cond_timedwait(&g_tm.cv, &g_tm.mu, &ts);
#endif
  }
  ext_mu_unlock(&g_tm.mu);
}
#ifdef _WIN32
#include <process.h>
static unsigned __stdcall tm_entry(void *x) { (void)x; tm_loop(); return 0; }
static void tm_wake(void) { WakeConditionVariable(&g_tm.cv); }
static void tm_start(void (*fire)(void)) {
  g_tm.fire = fire;
  g_tm.th = (HANDLE)_beginthreadex(NULL, 0, tm_entry, NULL, 0, NULL);
  g_tm.started = g_tm.th != NULL;
}
static void tm_join(void) { WaitForSingleObject(g_tm.th, INFINITE); CloseHandle(g_tm.th); }
static void nat_sleep_ms(uint32_t ms) { Sleep(ms); }
#else
static void *tm_entry(void *x) { (void)x; tm_loop(); return NULL; }
static void tm_wake(void) { pthread_cond_signal(&g_tm.cv); }
static void tm_start(void (*fire)(void)) {
  g_tm.fire = fire;
  g_tm.started = pthread_create(&g_tm.th, NULL, tm_entry, NULL) == 0;
}
static void tm_join(void) { pthread_join(g_tm.th, NULL); }
static void nat_sleep_ms(uint32_t ms) { usleep(ms * 1000u); }
#endif
static void tm_at_most(int64_t delay_ms) { // 已经约了更早的就不动
  uint64_t due = g_host->now_ns() + (uint64_t)(delay_ms > 0 ? delay_ms : 0) * 1000000u;
  ext_mu_lock(&g_tm.mu);
  if (!g_tm.due || due < g_tm.due) {
    g_tm.due = due;
    tm_wake();
  }
  ext_mu_unlock(&g_tm.mu);
}
static void tm_stop(void) {
  if (!g_tm.started) return;
  ext_mu_lock(&g_tm.mu);
  g_tm.quit = true;
  tm_wake();
  ext_mu_unlock(&g_tm.mu);
  tm_join();
  g_tm.started = g_tm.quit = false;
  g_tm.due = 0;
}
