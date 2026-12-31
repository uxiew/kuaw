// 本地回环 Bearer Token 认证控制服务与自动生成 kex / rex 多智能体协作 CLI：
// - 严格仅绑定回环接口（INADDR_LOOPBACK），使用操作系统 CSPRNG 生成 256-bit 随机令牌并以 0600 权限写入 $KUAW_NEX_HOME/server.json；
// - Windows 侧通过 LoadLibraryExW 动态加载系统 ws2_32.dll，保持可执行文件 PE 导入表 0 新增库；
// - 自动在 $KUAW_NEX_HOME/bin/ 生成 0755 可执行脚本 kex 与 rex，完整支持 whoami / ls / run --split / send --submit / send-key / capture --trim / wait / agent / close。
#pragma once
#include "pty_os.h"

#ifdef _WIN32
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
typedef uintptr_t PtySock;
#define PTY_BAD_SOCK ((PtySock)(~(uintptr_t)0))
typedef struct {
  int16_t sin_family;
  uint16_t sin_port;
  uint32_t sin_addr;
  char sin_zero[8];
} PtySockAddrIn;
typedef struct {
  uint16_t wVersion;
  uint16_t wHighVersion;
  char szDescription[257];
  char szSystemStatus[129];
  uint16_t iMaxSockets;
  uint16_t iMaxUdpDg;
  char *lpVendorInfo;
} PtyWsaData;

typedef struct {
  bool tried, ok;
  int (WINAPI *wsa_startup)(uint16_t, PtyWsaData *);
  PtySock (WINAPI *fn_socket)(int, int, int);
  int (WINAPI *fn_bind)(PtySock, const void *, int);
  int (WINAPI *fn_listen)(PtySock, int);
  PtySock (WINAPI *fn_accept)(PtySock, void *, int *);
  int (WINAPI *fn_getsockname)(PtySock, void *, int *);
  int (WINAPI *fn_recv)(PtySock, char *, int, int);
  int (WINAPI *fn_send)(PtySock, const char *, int, int);
  int (WINAPI *fn_shutdown)(PtySock, int);
  int (WINAPI *fn_closesocket)(PtySock);
} WinWs2Api;
static WinWs2Api g_ws2;

static bool ensure_win_ws2(void) {
  if (g_ws2.tried) return g_ws2.ok;
  g_ws2.tried = true;
  HMODULE m = LoadLibraryExW(L"ws2_32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!m) m = LoadLibraryW(L"ws2_32.dll");
  if (!m) return false;
  g_ws2.wsa_startup = (__typeof__(g_ws2.wsa_startup))(void *)GetProcAddress(m, "WSAStartup");
  g_ws2.fn_socket = (__typeof__(g_ws2.fn_socket))(void *)GetProcAddress(m, "socket");
  g_ws2.fn_bind = (__typeof__(g_ws2.fn_bind))(void *)GetProcAddress(m, "bind");
  g_ws2.fn_listen = (__typeof__(g_ws2.fn_listen))(void *)GetProcAddress(m, "listen");
  g_ws2.fn_accept = (__typeof__(g_ws2.fn_accept))(void *)GetProcAddress(m, "accept");
  g_ws2.fn_getsockname = (__typeof__(g_ws2.fn_getsockname))(void *)GetProcAddress(m, "getsockname");
  g_ws2.fn_recv = (__typeof__(g_ws2.fn_recv))(void *)GetProcAddress(m, "recv");
  g_ws2.fn_send = (__typeof__(g_ws2.fn_send))(void *)GetProcAddress(m, "send");
  g_ws2.fn_shutdown = (__typeof__(g_ws2.fn_shutdown))(void *)GetProcAddress(m, "shutdown");
  g_ws2.fn_closesocket = (__typeof__(g_ws2.fn_closesocket))(void *)GetProcAddress(m, "closesocket");
  if (!g_ws2.wsa_startup || !g_ws2.fn_socket || !g_ws2.fn_bind || !g_ws2.fn_listen ||
      !g_ws2.fn_accept || !g_ws2.fn_getsockname || !g_ws2.fn_recv || !g_ws2.fn_send ||
      !g_ws2.fn_shutdown || !g_ws2.fn_closesocket) {
    return false;
  }
  PtyWsaData wd;
  if (g_ws2.wsa_startup(0x0202, &wd) != 0) return false;
  g_ws2.ok = true;
  return true;
}
#elif KUAW_PTY_MOBILE
typedef int PtySock;
#define PTY_BAD_SOCK (-1)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
typedef int PtySock;
#define PTY_BAD_SOCK (-1)
#endif

static bool pty_csprng_hex(char out_hex[65]) {
  static const char hx[] = "0123456789abcdef";
  uint8_t raw[32];
#ifdef __APPLE__
  arc4random_buf(raw, sizeof raw);
#elif defined(_WIN32)
  typedef BOOLEAN(WINAPI *FnRtlRng)(PVOID, ULONG);
  HMODULE adv = LoadLibraryExW(L"advapi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  FnRtlRng rng = adv ? (FnRtlRng)(void *)GetProcAddress(adv, "SystemFunction036") : NULL;
  if (!rng || !rng(raw, (ULONG)sizeof raw)) return false;
#else
  int fd = open("/dev/urandom", O_RDONLY);
  if (fd < 0) return false;
  size_t off = 0;
  while (off < sizeof raw) {
    ssize_t r = read(fd, raw + off, sizeof raw - off);
    if (r <= 0) { close(fd); return false; }
    off += (size_t)r;
  }
  close(fd);
#endif
  for (int i = 0; i < 32; i++) {
    out_hex[i * 2] = hx[raw[i] >> 4];
    out_hex[i * 2 + 1] = hx[raw[i] & 15];
  }
  out_hex[64] = 0;
  return true;
}

static bool pty_mkdirp_mode(const char *dir, int mode) {
  if (!dir || !dir[0]) return false;
#ifdef _WIN32
  (void)mode;
  wchar_t w[1024];
  if (!MultiByteToWideChar(CP_UTF8, 0, dir, -1, w, 1024)) return false;
  size_t n = wcslen(w);
  for (size_t i = 0; i < n; i++) if (w[i] == L'/') w[i] = L'\\';
  while (n > 1 && w[n - 1] == L'\\' && !(n == 3 && w[1] == L':')) w[--n] = 0;
  DWORD a0 = GetFileAttributesW(w);
  if (a0 != INVALID_FILE_ATTRIBUTES) return (a0 & FILE_ATTRIBUTE_DIRECTORY) != 0;
  size_t i = (n >= 2 && w[1] == L':') ? 3 : 1;
  for (; i < n; i++) {
    if (w[i] != L'\\') continue;
    w[i] = 0;
    CreateDirectoryW(w, NULL);
    w[i] = L'\\';
  }
  return CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
#else
  char tmp[1024];
  size_t n = strlen(dir);
  if (n >= sizeof tmp) return false;
  memcpy(tmp, dir, n + 1);
  while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
  struct stat st;
  if (stat(tmp, &st) == 0) return S_ISDIR(st.st_mode);
  for (size_t i = 1; i < n; i++) {
    if (tmp[i] != '/') continue;
    tmp[i] = 0;
    (void)mkdir(tmp, (mode_t)mode);
    tmp[i] = '/';
  }
  if (mkdir(tmp, (mode_t)mode) == 0) return true;
  return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static bool pty_write_file_mode(const char *path, const char *content, size_t len, int mode) {
#ifdef _WIN32
  (void)mode;
  wchar_t w[1024];
  if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024)) return false;
  FILE *f = _wfopen(w, L"wb");
  if (!f) return false;
  bool ok = (!len || fwrite(content, 1, len, f) == len) && fclose(f) == 0;
  if (!ok && f) fclose(f);
  return ok;
#else
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, (mode_t)mode);
  if (fd < 0) return false;
  (void)fchmod(fd, (mode_t)mode);
  size_t off = 0;
  while (off < len) {
    ssize_t wr = write(fd, content + off, len - off);
    if (wr <= 0) { close(fd); return false; }
    off += (size_t)wr;
  }
  close(fd);
  return true;
#endif
}

// 退出时删掉 server.json，但只删自己写的：更新后重启，新进程先起来、旧进程后退出，照删的话新进程的 kex 命令就全断了
static void pty_drop_server_json(const char *nex_home, const char *token) {
  char path[1080], got[256] = {0};
#ifdef _WIN32
  wchar_t w[1080];
  snprintf(path, sizeof path, "%s\\server.json", nex_home);
  if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1080)) return;
  FILE *f = _wfopen(w, L"rb");
#else
  snprintf(path, sizeof path, "%s/server.json", nex_home);
  FILE *f = fopen(path, "rb");
#endif
  if (!f) return;
  (void)!fread(got, 1, sizeof got - 1, f);
  fclose(f);
  if (!strstr(got, token)) return;
#ifdef _WIN32
  DeleteFileW(w);
#else
  (void)unlink(path);
#endif
}

static const char *KEX_POSIX_SCRIPT =
  "#!/bin/sh\n"
  "set -eu\n"
  "SELF_DIR=$(CDPATH= cd -- \"$(dirname -- \"$0\")\" && pwd)\n"
  "NEX_HOME=\"${KUAW_NEX_HOME:-$(dirname -- \"$SELF_DIR\")}\"\n"
  "META=\"$NEX_HOME/server.json\"\n"
  "if [ ! -f \"$META\" ]; then\n"
  "  echo \"kex: Nex control server is not running ($META missing)\" >&2\n"
  "  exit 1\n"
  "fi\n"
  "HOST=$(sed -n 's/.*\"host\":\"\\([^\"]*\\)\".*/\\1/p' \"$META\" | head -n 1)\n"
  "PORT=$(sed -n 's/.*\"port\":\\([0-9][0-9]*\\).*/\\1/p' \"$META\" | head -n 1)\n"
  "TOKEN=$(sed -n 's/.*\"token\":\"\\([^\"]*\\)\".*/\\1/p' \"$META\" | head -n 1)\n"
  "SCH=\"ht\"\"tp\"\n"
  "BASE=\"${SCH}://${HOST}:${PORT}\"\n"
  "jstr() {\n"
  "  printf '%s' \"$1\" | awk 'BEGIN{ORS=\"\";print \"\\\"\"} {\n"
  "    gsub(/\\\\/, \"\\\\\\\\\"); gsub(/\"/, \"\\\\\\\"\"); gsub(/\\t/, \"\\\\t\"); gsub(/\\r/, \"\\\\r\");\n"
  "    if (NR > 1) printf \"\\\\n\";\n"
  "    printf \"%s\", $0;\n"
  "  } END{print \"\\\"\"}'\n"
  "}\n"
  "rpc() {\n"
  "  curl -fsS -X \"$1\" -H \"Authorization: Bearer $TOKEN\" -H \"Content-Type: application/json\" ${3:+--data-binary \"$3\"} \"$BASE$2\"\n"
  "}\n"
  "CMD=\"${1:-help}\"\n"
  "[ $# -gt 0 ] && shift || true\n"
  "PANE=\"${KUAW_NEX_PANE_ID:-${REX_BLOCK:-0}}\"\n"
  "SESS=\"${KUAW_NEX_SESSION_ID:-}\"\n"
  "if [ \"$CMD\" = \"block\" ]; then\n"
  "  SUB=\"${1:-ls}\"; [ $# -gt 0 ] && shift || true\n"
  "  if [ \"$SUB\" = \"rename\" ]; then\n"
  "    while [ $# -gt 1 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) PANE=\"$2\"; shift 2 ;; *) break ;; esac\n"
  "    done\n"
  "    NAME=\"${1:-}\"\n"
  "    rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"rename_block\\\",\\\"paneId\\\":$PANE,\\\"name\\\":$(jstr \"$NAME\")}\" >/dev/null\n"
  "    exit 0\n"
  "  fi\n"
  "  CMD=\"$SUB\"\n"
  "fi\n"
  "case \"$CMD\" in\n"
  "  whoami)\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) PANE=\"$2\"; shift 2 ;; *) shift ;; esac\n"
  "    done\n"
  "    rpc GET \"/v1/whoami?pane=$PANE\"\n"
  "    printf '\\n'\n"
  "    ;;\n"
  "  ls|list)\n"
  "    QUIET=0\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in -q|--quiet) QUIET=1; shift ;; *) shift ;; esac\n"
  "    done\n"
  "    RES=$(rpc GET \"/v1/ls\")\n"
  "    if [ \"$QUIET\" = \"1\" ]; then\n"
  "      printf '%s\\n' \"$RES\" | tr '{' '\\n' | sed -n 's/.*\"id\":\\([0-9][0-9]*\\).*/\\1/p'\n"
  "    else\n"
  "      printf '%s\\n' \"$RES\"\n"
  "    fi\n"
  "    ;;\n"
  "  ports)\n"
  "    QUIET=0\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) PANE=\"$2\"; shift 2 ;; -q|--quiet) QUIET=1; shift ;; *) PANE=\"$1\"; shift ;; esac\n"
  "    done\n"
  "    RES=$(rpc GET \"/v1/ports?pane=$PANE\")\n"
  "    if [ \"$QUIET\" = \"1\" ]; then\n"
  "      printf '%s\\n' \"$RES\" | sed -n 's/.*\"ports\":\\[\\([^]]*\\)\\].*/\\1/p' | tr ',' '\\n' | sed '/^$/d'\n"
  "    else\n"
  "      printf '%s\\n' \"$RES\"\n"
  "    fi\n"
  "    ;;\n"
  "  new)\n"
  "    SPLIT=\"session\"; CWD_ARG=\"\"; TITLE_ARG=\"\"; RAW_JSON=0\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        -w|--window) SPLIT=\"window\"; shift ;;\n"
  "        -c|--cwd) CWD_ARG=\"$2\"; shift 2 ;;\n"
  "        -n|--name|--label|--title) TITLE_ARG=\"$2\"; shift 2 ;;\n"
  "        --session) SESS=\"$2\"; shift 2 ;;\n"
  "        --json) RAW_JSON=1; shift ;;\n"
  "        --) shift; break ;;\n"
  "        *) break ;;\n"
  "      esac\n"
  "    done\n"
  "    RUN_CMD=\"$*\"\n"
  "    BODY=\"{\\\"parentPaneId\\\":$PANE,\\\"sessionId\\\":$(jstr \"$SESS\"),\\\"split\\\":$(jstr \"$SPLIT\"),\\\"focus\\\":true,\\\"cwd\\\":$(jstr \"$CWD_ARG\"),\\\"title\\\":$(jstr \"$TITLE_ARG\"),\\\"cmd\\\":$(jstr \"$RUN_CMD\")}\"\n"
  "    RES=$(rpc POST \"/v1/run\" \"$BODY\")\n"
  "    if [ \"$RAW_JSON\" = \"1\" ]; then printf '%s\\n' \"$RES\"; else printf '%s\\n' \"$RES\" | sed -n 's/.*\"paneId\":\\([0-9][0-9]*\\).*/\\1/p'; fi\n"
  "    ;;\n"
  "  run|split)\n"
  "    SPLIT=\"right\"; CWD_ARG=\"\"; TITLE_ARG=\"\"; RAW_JSON=0; FOCUS=\"true\"\n"
  "    if [ \"$CMD\" = \"split\" ] && [ $# -gt 0 ]; then\n"
  "      case \"$1\" in right|left|above|below|down|up|horizontal|vertical) SPLIT=\"$1\"; shift ;; esac\n"
  "    fi\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --split) SPLIT=\"$2\"; shift 2 ;;\n"
  "        -c|--cwd) CWD_ARG=\"$2\"; shift 2 ;;\n"
  "        --title|--label|-n) TITLE_ARG=\"$2\"; shift 2 ;;\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --session) SESS=\"$2\"; shift 2 ;;\n"
  "        --no-focus|-d) FOCUS=\"false\"; shift ;;\n"
  "        --json) RAW_JSON=1; shift ;;\n"
  "        --) shift; break ;;\n"
  "        *) break ;;\n"
  "      esac\n"
  "    done\n"
  "    RUN_CMD=\"$*\"\n"
  "    BODY=\"{\\\"parentPaneId\\\":$PANE,\\\"sessionId\\\":$(jstr \"$SESS\"),\\\"split\\\":$(jstr \"$SPLIT\"),\\\"focus\\\":$FOCUS,\\\"cwd\\\":$(jstr \"$CWD_ARG\"),\\\"title\\\":$(jstr \"$TITLE_ARG\"),\\\"cmd\\\":$(jstr \"$RUN_CMD\")}\"\n"
  "    RES=$(rpc POST \"/v1/run\" \"$BODY\")\n"
  "    if [ \"$RAW_JSON\" = \"1\" ]; then printf '%s\\n' \"$RES\"; else printf '%s\\n' \"$RES\" | sed -n 's/.*\"paneId\":\\([0-9][0-9]*\\).*/\\1/p'; fi\n"
  "    ;;\n"
  "  focus)\n"
  "    TGT=\"next\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) TGT=\"$2\"; shift 2 ;; *) TGT=\"$1\"; shift ;; esac\n"
  "    done\n"
  "    rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"focus\\\",\\\"paneId\\\":$PANE,\\\"target\\\":$(jstr \"$TGT\")}\" >/dev/null\n"
  "    ;;\n"
  "  zoom)\n"
  "    MODE=\"toggle\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --on) MODE=\"on\"; shift ;; --off) MODE=\"off\"; shift ;; --pane|-t|-b) PANE=\"$2\"; shift 2 ;; *) PANE=\"$1\"; shift ;; esac\n"
  "    done\n"
  "    rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"zoom\\\",\\\"paneId\\\":$PANE,\\\"mode\\\":\\\"$MODE\\\"}\" >/dev/null\n"
  "    ;;\n"
  "  swap|move)\n"
  "    TGT=\"\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) PANE=\"$2\"; shift 2 ;; *) TGT=\"$1\"; shift ;; esac\n"
  "    done\n"
  "    rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"swap\\\",\\\"paneId\\\":$PANE,\\\"target\\\":$(jstr \"$TGT\")}\" >/dev/null\n"
  "    ;;\n"
  "  resize)\n"
  "    COLS=0; ROWS=0; DIR=\"\"; DELTA=5\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --cols) COLS=\"$2\"; shift 2 ;;\n"
  "        --rows) ROWS=\"$2\"; shift 2 ;;\n"
  "        left|right|up|down) DIR=\"$1\"; shift ;;\n"
  "        *) DELTA=\"$1\"; shift ;;\n"
  "      esac\n"
  "    done\n"
  "    if [ \"$COLS\" != \"0\" ] || [ \"$ROWS\" != \"0\" ]; then\n"
  "      rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"resize_grid\\\",\\\"paneId\\\":$PANE,\\\"cols\\\":$COLS,\\\"rows\\\":$ROWS}\" >/dev/null\n"
  "    else\n"
  "      rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"resize_split\\\",\\\"paneId\\\":$PANE,\\\"dir\\\":$(jstr \"$DIR\"),\\\"delta\\\":$DELTA}\" >/dev/null\n"
  "    fi\n"
  "    ;;\n"
  "  open)\n"
  "    TGT=\".\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) PANE=\"$2\"; shift 2 ;; *) TGT=\"$1\"; shift ;; esac\n"
  "    done\n"
  "    rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"open\\\",\\\"paneId\\\":$PANE,\\\"target\\\":$(jstr \"$TGT\")}\" >/dev/null\n"
  "    ;;\n"
  "  preview|markdown|md)\n"
  "    SPLIT=\"right\"; LINE=0; TGT=\"\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --split|-s) SPLIT=\"$2\"; shift 2 ;;\n"
  "        --line|-l) LINE=\"$2\"; shift 2 ;;\n"
  "        -w|--window) SPLIT=\"window\"; shift ;;\n"
  "        --) shift; TGT=\"${1:-}\"; break ;;\n"
  "        *) TGT=\"$1\"; shift ;;\n"
  "      esac\n"
  "    done\n"
  "    [ -z \"$TGT\" ] && TGT=\"README.md\"\n"
  "    case \"$TGT\" in /*) ;; *) TGT=\"$(pwd)/$TGT\" ;; esac\n"
  "    rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"preview\\\",\\\"paneId\\\":$PANE,\\\"delta\\\":$LINE,\\\"dir\\\":$(jstr \"$SPLIT\"),\\\"target\\\":$(jstr \"$TGT\")}\" >/dev/null\n"
  "    ;;\n"
  "  diff)\n"
  "    SPLIT=\"right\"; SCOPE=\"auto\"; TGT=\"\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --split|-s) SPLIT=\"$2\"; shift 2 ;;\n"
  "        --head) SCOPE=\"head\"; shift ;;\n"
  "        --worktree) SCOPE=\"worktree\"; shift ;;\n"
  "        -w|--window) SPLIT=\"window\"; shift ;;\n"
  "        --) shift; TGT=\"${1:-}\"; break ;;\n"
  "        *) TGT=\"$1\"; shift ;;\n"
  "      esac\n"
  "    done\n"
  "    [ -z \"$TGT\" ] && TGT=\"$(pwd)\"\n"
  "    case \"$TGT\" in /*) ;; *) TGT=\"$(pwd)/$TGT\" ;; esac\n"
  "    rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"preview_diff\\\",\\\"paneId\\\":$PANE,\\\"mode\\\":$(jstr \"$SCOPE\"),\\\"dir\\\":$(jstr \"$SPLIT\"),\\\"target\\\":$(jstr \"$TGT\")}\" >/dev/null\n"
  "    ;;\n"
  "  session|window)\n"
  "    NOUN=\"$CMD\"; SUB=\"${1:-ls}\"; [ $# -gt 0 ] && shift || true\n"
  "    case \"$SUB\" in\n"
  "      ls|list) rpc GET \"/v1/ls\"; printf '\\n' ;;\n"
  "      new)\n"
  "        CWD_ARG=\"\"; TITLE_ARG=\"\"\n"
  "        while [ $# -gt 0 ]; do\n"
  "          case \"$1\" in -c|--cwd) CWD_ARG=\"$2\"; shift 2 ;; -n|--name|--label) TITLE_ARG=\"$2\"; shift 2 ;; --) shift; break ;; *) break ;; esac\n"
  "        done\n"
  "        RES=$(rpc POST \"/v1/run\" \"{\\\"parentPaneId\\\":$PANE,\\\"split\\\":\\\"$NOUN\\\",\\\"focus\\\":true,\\\"cwd\\\":$(jstr \"$CWD_ARG\"),\\\"title\\\":$(jstr \"$TITLE_ARG\"),\\\"cmd\\\":$(jstr \"$*\")}\")\n"
  "        printf '%s\\n' \"$RES\" | sed -n 's/.*\"paneId\":\\([0-9][0-9]*\\).*/\\1/p'\n"
  "        ;;\n"
  "      focus)\n"
  "        rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"focus_${NOUN}\\\",\\\"paneId\\\":$PANE,\\\"target\\\":$(jstr \"${1:-}\")}\" >/dev/null\n"
  "        ;;\n"
  "      rename)\n"
  "        TGT=\"${1:-}\"; NAME=\"${2:-}\"\n"
  "        rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"rename_${NOUN}\\\",\\\"paneId\\\":$PANE,\\\"target\\\":$(jstr \"$TGT\"),\\\"name\\\":$(jstr \"$NAME\")}\" >/dev/null\n"
  "        ;;\n"
  "      kill|close)\n"
  "        rpc POST \"/v1/action\" \"{\\\"action\\\":\\\"close_${NOUN}\\\",\\\"paneId\\\":$PANE,\\\"target\\\":$(jstr \"${1:-}\")}\" >/dev/null\n"
  "        ;;\n"
  "    esac\n"
  "    ;;\n"
  "  send)\n"
  "    SUBMIT=\"false\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --submit) SUBMIT=\"true\"; shift ;;\n"
  "        --) shift; break ;;\n"
  "        *) break ;;\n"
  "      esac\n"
  "    done\n"
  "    TXT=\"$*\"\n"
  "    BODY=\"{\\\"paneId\\\":$PANE,\\\"submit\\\":$SUBMIT,\\\"text\\\":$(jstr \"$TXT\")}\"\n"
  "    rpc POST \"/v1/send\" \"$BODY\" >/dev/null\n"
  "    ;;\n"
  "  send-key)\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) PANE=\"$2\"; shift 2 ;; --) shift; break ;; *) break ;; esac\n"
  "    done\n"
  "    KEY=\"${1:-Enter}\"\n"
  "    BODY=\"{\\\"paneId\\\":$PANE,\\\"key\\\":$(jstr \"$KEY\")}\"\n"
  "    rpc POST \"/v1/send-key\" \"$BODY\" >/dev/null\n"
  "    ;;\n"
  "  capture)\n"
  "    LINES=0; SB=\"false\"; TRIM=\"false\"; RAW_JSON=0\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --lines|-n) LINES=\"$2\"; shift 2 ;;\n"
  "        --scrollback|-S) SB=\"true\"; shift ;;\n"
  "        --trim|-t) TRIM=\"true\"; shift ;;\n"
  "        --json) RAW_JSON=1; shift ;;\n"
  "        *) shift ;;\n"
  "      esac\n"
  "    done\n"
  "    FMT=$([ \"$RAW_JSON\" = \"1\" ] && echo \"json\" || echo \"plain\")\n"
  "    BODY=\"{\\\"paneId\\\":$PANE,\\\"lines\\\":$LINES,\\\"scrollback\\\":$SB,\\\"trim\\\":$TRIM,\\\"format\\\":\\\"$FMT\\\"}\"\n"
  "    rpc POST \"/v1/capture\" \"$BODY\"\n"
  "    [ \"$RAW_JSON\" = \"1\" ] && printf '\\n' || true\n"
  "    ;;\n"
  "  wait)\n"
  "    PAT=\"\"; IDLE=0; WEXIT=\"false\"; TMO=10000\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --pattern|-p) PAT=\"$2\"; shift 2 ;;\n"
  "        --idle|--idle-ms) IDLE=\"$2\"; shift 2 ;;\n"
  "        --exit) WEXIT=\"true\"; shift ;;\n"
  "        --timeout|--timeout-ms) TMO=\"$2\"; shift 2 ;;\n"
  "        --*) echo \"kex wait: unknown option $1\" >&2; exit 2 ;;\n" // 不拦的话它会被当成要等的文字，白等到超时
  "        *) PAT=\"$1\"; shift ;;\n"
  "      esac\n"
  "    done\n"
  "    BODY=\"{\\\"paneId\\\":$PANE,\\\"pattern\\\":$(jstr \"$PAT\"),\\\"idleMs\\\":$IDLE,\\\"waitExit\\\":$WEXIT,\\\"timeoutMs\\\":$TMO}\"\n"
  "    rpc POST \"/v1/wait\" \"$BODY\"\n"
  "    printf '\\n'\n"
  "    ;;\n"
  "  agent)\n"
  "    ANAME=\"\"; ASTATE=\"working\"; AKIND=\"\"; AMSG=\"\"\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in\n"
  "        --pane|-t|-b) PANE=\"$2\"; shift 2 ;;\n"
  "        --name) ANAME=\"$2\"; shift 2 ;;\n"
  "        --state) ASTATE=\"$2\"; shift 2 ;;\n"
  "        --kind) AKIND=\"$2\"; shift 2 ;;\n"
  "        --msg|--summary) AMSG=\"$2\"; shift 2 ;;\n"
  "        *) shift ;;\n"
  "      esac\n"
  "    done\n"
  "    BODY=\"{\\\"paneId\\\":$PANE,\\\"agent\\\":$(jstr \"$ANAME\"),\\\"state\\\":$(jstr \"$ASTATE\"),\\\"kind\\\":$(jstr \"$AKIND\"),\\\"summary\\\":$(jstr \"$AMSG\")}\"\n"
  "    rpc POST \"/v1/agent\" \"$BODY\"\n"
  "    printf '\\n'\n"
  "    ;;\n"
  "  close)\n"
  "    while [ $# -gt 0 ]; do\n"
  "      case \"$1\" in --pane|-t|-b) PANE=\"$2\"; shift 2 ;; *) PANE=\"$1\"; shift ;; esac\n"
  "    done\n"
  "    BODY=\"{\\\"paneId\\\":$PANE}\"\n"
  "    rpc POST \"/v1/close\" \"$BODY\"\n"
  "    printf '\\n'\n"
  "    ;;\n"
  "  skill)\n"
  "    cat <<'KEX_SKILL_EOF'\n"
  "---\n"
  "name: kex-terminal-orchestration\n"
  "description: Orchestrate split panes, background tasks, interactive CLIs, dev-server ports, and agent status badges inside Kex via the local authenticated kex / rex CLI.\n"
  "---\n"
  "# Kex Multi-Agent Terminal Orchestration\n"
  "\n"
  "- Inspect current pane, workspace, and listening TCP ports: `kex whoami`, `kex ls` (`-q` for pane IDs only), and `kex ports [--pane <id>] [-q]`.\n"
  "- Spawn split panes or tabs: `kex run --split <right|below|window|session> --title <label> [-d] -- <cmd>`.\n"
  "- Drive interactive processes: `kex send --pane <id> --submit \"<cmd>\"` or `kex send-key --pane <id> <Enter|Ctrl+C|Escape>`.\n"
  "- Wait and read output cleanly: `kex wait --pane <id> --pattern \"<text>\" --idle-ms 200 --timeout-ms 10000` then `kex capture --pane <id> --trim --scrollback`.\n"
  "- Report live agent status to Kex sidebar: `kex agent --name <claude|codex|gemini> --state <working|blocked|attention|done|error|clear> --summary \"<status>\"`.\n"
  "- Open native split previews (zero WebView): `kex preview [--split right|below|window] <README.md|file.ts|img.png>` and `kex diff [--head|--worktree] [dir]`.\n"
  "- Manage layout and lifecycle: `kex focus <id|next|prev>`, `kex zoom`, `kex resize <left|right|up|down> 5`, `kex close --pane <id>`.\n"
  "KEX_SKILL_EOF\n"
  "    ;;\n"
  "  *)\n"
  "    echo \"Usage: rex|kex <new|ls|ports|run|split|preview|diff|focus|zoom|swap|resize|send|send-key|capture|wait|agent|open|close|session|window|block|whoami|skill> [options]\" >&2\n"
  "    exit 2\n"
  "    ;;\n"
  "esac\n";

static bool pty_install_kex_cli(const char *nex_home, uint16_t port, const char *token) {
  if (!pty_mkdirp_mode(nex_home, 0700)) return false;
  char bin_dir[1024], meta_path[1024], kex_path[1024], rex_path[1024];
#ifdef _WIN32
  snprintf(bin_dir, sizeof bin_dir, "%s\\bin", nex_home);
  snprintf(meta_path, sizeof meta_path, "%s\\server.json", nex_home);
  snprintf(kex_path, sizeof kex_path, "%s\\bin\\kex", nex_home);
  snprintf(rex_path, sizeof rex_path, "%s\\bin\\rex", nex_home);
#else
  snprintf(bin_dir, sizeof bin_dir, "%s/bin", nex_home);
  snprintf(meta_path, sizeof meta_path, "%s/server.json", nex_home);
  snprintf(kex_path, sizeof kex_path, "%s/bin/kex", nex_home);
  snprintf(rex_path, sizeof rex_path, "%s/bin/rex", nex_home);
#endif
  if (!pty_mkdirp_mode(bin_dir, 0755)) return false;

  PtyBuf meta;
  pty_buf_init(&meta, 256);
  unsigned long self_pid =
#ifdef _WIN32
    (unsigned long)GetCurrentProcessId();
#else
    (unsigned long)getpid();
#endif
  pty_buf_printf(&meta, "{\"host\":\"127.0.0.1\",\"port\":%u,\"token\":\"%s\",\"pid\":%lu}\n",
                 (unsigned)port, token, self_pid);
  bool ok = meta.data && pty_write_file_mode(meta_path, meta.data, meta.len, 0600);
  pty_buf_free(&meta);
  if (!ok) return false;

  size_t slen = strlen(KEX_POSIX_SCRIPT);
  if (!pty_write_file_mode(kex_path, KEX_POSIX_SCRIPT, slen, 0755)) return false;
  if (!pty_write_file_mode(rex_path, KEX_POSIX_SCRIPT, slen, 0755)) return false;
  return true;
}

static int pty_sock_recv(PtySock s, char *buf, int len) {
#ifdef _WIN32
  return g_ws2.fn_recv(s, buf, len, 0);
#elif !KUAW_PTY_MOBILE
  return (int)recv(s, buf, (size_t)len, 0);
#else
  (void)s; (void)buf; (void)len;
  return -1;
#endif
}

static void pty_sock_send_all(PtySock s, const char *buf, size_t len) {
#ifdef _WIN32
  size_t off = 0;
  while (off < len) {
    int n = g_ws2.fn_send(s, buf + off, (int)(len - off), 0);
    if (n <= 0) break;
    off += (size_t)n;
  }
#elif !KUAW_PTY_MOBILE
  size_t off = 0;
  int flags = 0;
#ifdef MSG_NOSIGNAL
  flags = MSG_NOSIGNAL;
#endif
  while (off < len) {
    ssize_t n = send(s, buf + off, len - off, flags);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) continue;
      break;
    }
    off += (size_t)n;
  }
#else
  (void)s; (void)buf; (void)len;
#endif
}

static void pty_sock_close(PtySock s) {
  if (s == PTY_BAD_SOCK) return;
#ifdef _WIN32
  if (g_ws2.ok) {
    g_ws2.fn_shutdown(s, 2);
    g_ws2.fn_closesocket(s);
  }
#elif !KUAW_PTY_MOBILE
  shutdown(s, SHUT_RDWR);
  close(s);
#endif
}

static void pty_http_reply(PtySock s, int status, const char *status_text, const char *ctype, const char *body, size_t body_len) {
  char hdr[256];
  int hl = snprintf(hdr, sizeof hdr,
    "HTTP/1.1 %d %s\r\n"
    "Content-Type: %s\r\n"
    "Content-Length: %u\r\n"
    "Connection: close\r\n\r\n",
    status, status_text, ctype, (unsigned)body_len);
  if (hl > 0) pty_sock_send_all(s, hdr, (size_t)hl);
  if (body_len && body) pty_sock_send_all(s, body, body_len);
}
