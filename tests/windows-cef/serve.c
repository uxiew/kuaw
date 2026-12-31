// 验收用的本地小网站：serve <网页目录> <写端口号的文件>。只监听 127.0.0.1，端口由系统挑。
// 不用 PowerShell 写：Chromium 会先建几条空连接占着，单线程的服务器会被它卡死。这里一条连接一个线程。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <process.h>
typedef int socklen_t;
#else
#include <arpa/inet.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int SOCKET;
#define closesocket close
#define INVALID_SOCKET (-1)
#endif

static char g_root[1024];
static const char *type_of(const char *p) {
  const char *e = strrchr(p, '.');
  if (e && !strcmp(e, ".js")) return "text/javascript";
  if (e && !strcmp(e, ".css")) return "text/css";
  if (e && !strcmp(e, ".ttf")) return "font/ttf";
  return e && strcmp(e, ".html") ? "application/octet-stream" : "text/html; charset=utf-8";
}
static void put(SOCKET s, const char *b, size_t n) {
  while (n) {
    int w = (int)send(s, b, n > 65536 ? 65536 : (int)n, 0);
    if (w <= 0) return;
    b += w;
    n -= (size_t)w;
  }
}
static void reply(SOCKET s, const char *code, const char *type, const char *body, size_t n) {
  char h[256];
  int k = snprintf(h, sizeof h, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", code, type, (unsigned long)n);
  put(s, h, (size_t)k);
  put(s, body, n);
}
static void serve(SOCKET s) {
  char q[4096], path[1400];
  int n = 0, r;
  while (n < (int)sizeof q - 1 && (r = (int)recv(s, q + n, sizeof q - 1 - (size_t)n, 0)) > 0) {
    n += r;
    q[n] = 0;
    if (strstr(q, "\r\n\r\n")) break;
  }
  q[n] = 0;
  char *u = strchr(q, ' '), *e = u ? strpbrk(u + 1, " ?") : NULL;
  if (!e) return;
  *e = 0;
  u++;
  if (!strcmp(u, "/one") || !strcmp(u, "/two") || !strncmp(u, "/blue", 5)) {
    char b[400];
    int k = snprintf(b, sizeof b, "<!doctype html><title>页面 %s</title><body style=\"background:#0000ff;color:#fff\">%s<script>kuaw.postMessage('opened '+location.href)</script>", u + 1, u + 1);
    reply(s, "200 OK", type_of(""), b, (size_t)k);
    return;
  }
  snprintf(path, sizeof path, "%s%s", g_root, !strcmp(u, "/app") ? "/app.html" : u);
  FILE *f = strstr(u, "..") ? NULL : fopen(path, "rb"); // 脚本传的是相对路径 web，外面的目录名有中文也不影响
  if (!f) {
    reply(s, "404 Not Found", "text/plain", "404", 3);
    return;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    reply(s, "404 Not Found", "text/plain", "404", 3);
    return;
  }
  long len = ftell(f);
  if (len < 0) {
    fclose(f);
    reply(s, "404 Not Found", "text/plain", "404", 3);
    return;
  }
  rewind(f);
  char *b = (char *)malloc((size_t)len + 1);
  if (b && fread(b, 1, (size_t)len, f) == (size_t)len) reply(s, "200 OK", type_of(path), b, (size_t)len);
  else reply(s, "500 Internal Server Error", "text/plain", "500", 3);
  free(b);
  fclose(f);
}
#ifdef _WIN32
static unsigned __stdcall one(void *p) {
#else
static void *one(void *p) {
#endif
  SOCKET s = (SOCKET)(size_t)p;
  serve(s);
  shutdown(s, 1);
  closesocket(s);
  return 0;
}
int main(int argc, char **argv) {
  if (argc < 3) return 2;
  snprintf(g_root, sizeof g_root, "%s", argv[1]);
#ifdef _WIN32
  WSADATA w;
  WSAStartup(MAKEWORD(2, 2), &w);
#else
  signal(SIGPIPE, SIG_IGN);
#endif
  SOCKET l = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t n = sizeof a;
  if (l == INVALID_SOCKET || bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 64) || getsockname(l, (struct sockaddr *)&a, &n)) return 1;
  FILE *f = fopen(argv[2], "wb");
  if (!f) return 1;
  fprintf(f, "%d", ntohs(a.sin_port));
  fclose(f);
  for (;;) {
    SOCKET c = accept(l, NULL, NULL);
    if (c == INVALID_SOCKET) continue;
#ifdef _WIN32
    HANDLE t = (HANDLE)_beginthreadex(NULL, 0, one, (void *)(size_t)c, 0, NULL);
    if (t) CloseHandle(t);
#else
    pthread_t t;
    if (!pthread_create(&t, NULL, one, (void *)(size_t)c)) pthread_detach(t);
#endif
  }
}
