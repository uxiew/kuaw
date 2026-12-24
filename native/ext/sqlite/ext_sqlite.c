// 官方可选社区引擎桥接插件 ext-sqlite（基于官方 SQLite 3.49+ Amalgamation）：
// - 所有 SQL 编译、百万行批量写入与聚合扫描均在 kuaw_ext_v1 独立后台 C Worker 线程串行（KUAW_EXT_SERIAL）执行，UI 主线程 0 介入；
// - 支持 UTF-8 文件库与 :memory: 内存库、WAL 高并发日志、FTS5 全文检索、JSON1 函数以及 KSQLP 二进制参数绑定（NULL/INT64/FLOAT64/TEXT/BLOB）；
// - queryBinary 直接生成紧凑 KSQL 二进制结果帧并通过零拷贝 ArrayBuffer 移交 JS（0 memcpy，BLOB 列直接在 JS 侧映射为 Uint8Array 视图）。
#include "kuaw_ext.h"
#include "sqlite3.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KSQL_MAGIC 0x4c51534bu // "KSQL"
#define KSQLP_MAGIC 0x504c5153u // "SQLP"
#define MAX_SQLITE_DBS 64

enum {
  KSQL_NULL = 0,
  KSQL_INT64 = 1,
  KSQL_FLOAT64 = 2,
  KSQL_TEXT = 3,
  KSQL_BLOB = 4
};

typedef struct {
  sqlite3 *dbs[MAX_SQLITE_DBS + 1];
} SqliteExtState;

typedef struct {
  uint8_t *data;
  size_t len;
  size_t cap;
  const KuawExtHostApi *host;
  bool oom;
} DynBuf;

static void dbuf_init(DynBuf *b, const KuawExtHostApi *host, size_t init_cap) {
  b->host = host;
  b->len = 0;
  b->cap = init_cap ? init_cap : 256u;
  b->data = (uint8_t *)malloc(b->cap);
  b->oom = (b->data == NULL);
}

static void dbuf_free(DynBuf *b) {
  free(b->data);
  b->data = NULL;
  b->len = b->cap = 0;
}

static bool dbuf_reserve(DynBuf *b, size_t add) {
  if (b->oom) return false;
  if (b->len + add <= b->cap) return true;
  size_t ncap = b->cap ? b->cap : 256u;
  while (ncap < b->len + add) {
    if (ncap > (size_t)-1 / 2u) { b->oom = true; return false; }
    ncap *= 2u;
  }
  uint8_t *nb = (uint8_t *)realloc(b->data, ncap);
  if (!nb) {
    b->oom = true;
    return false;
  }
  b->data = nb;
  b->cap = ncap;
  return true;
}

static void dbuf_put(DynBuf *b, const void *src, size_t n) {
  if (!n || !dbuf_reserve(b, n)) return;
  memcpy(b->data + b->len, src, n);
  b->len += n;
}

static void dbuf_putc(DynBuf *b, char c) { dbuf_put(b, &c, 1); }
static void dbuf_puts(DynBuf *b, const char *s) { if (s) dbuf_put(b, s, strlen(s)); }
static void dbuf_put_u8(DynBuf *b, uint8_t v) { dbuf_put(b, &v, 1); }
static void dbuf_put_u32(DynBuf *b, uint32_t v) { dbuf_put(b, &v, 4); }
static void dbuf_put_i64(DynBuf *b, int64_t v) { dbuf_put(b, &v, 8); }
static void dbuf_put_f64(DynBuf *b, double v) { dbuf_put(b, &v, 8); }

static void dbuf_put_json_str(DynBuf *b, const char *s, size_t n) {
  static const char hex[] = "0123456789abcdef";
  dbuf_putc(b, '"');
  for (size_t i = 0; i < n; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c == '"') dbuf_puts(b, "\\\"");
    else if (c == '\\') dbuf_puts(b, "\\\\");
    else if (c == '\b') dbuf_puts(b, "\\b");
    else if (c == '\f') dbuf_puts(b, "\\f");
    else if (c == '\n') dbuf_puts(b, "\\n");
    else if (c == '\r') dbuf_puts(b, "\\r");
    else if (c == '\t') dbuf_puts(b, "\\t");
    else if (c < 0x20) {
      char esc[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
      dbuf_put(b, esc, 6);
    } else {
      dbuf_putc(b, (char)c);
    }
  }
  dbuf_putc(b, '"');
}

static bool sqlite_ext_init(const KuawExtHostApi *host, void **out_state) {
  (void)host;
  if (sqlite3_initialize() != SQLITE_OK) return false;
  SqliteExtState *st = (SqliteExtState *)calloc(1, sizeof *st);
  if (!st) return false;
  *out_state = st;
  return true;
}

static void sqlite_ext_cleanup(const KuawExtHostApi *host, void *state) {
  (void)host;
  SqliteExtState *st = (SqliteExtState *)state;
  if (!st) return;
  for (int i = 1; i <= MAX_SQLITE_DBS; i++) {
    if (st->dbs[i]) {
      sqlite3_close_v2(st->dbs[i]);
      st->dbs[i] = NULL;
    }
  }
  free(st);
}

static bool parse_db_and_sql(const KuawExtCall *call, SqliteExtState *st, sqlite3 **out_db, const char **out_sql, KuawExtResult *res) {
  if (!st || !call->text || !call->text[0]) {
    kuaw_ext_err(res, call->host, "SQLite 请求参数为空");
    return false;
  }
  const char *nl = strchr(call->text, '\n');
  int id = atoi(call->text);
  if (id < 1 || id > MAX_SQLITE_DBS || !st->dbs[id]) {
    kuaw_ext_err(res, call->host, "无效或已关闭的 SQLite 数据库句柄");
    return false;
  }
  *out_db = st->dbs[id];
  *out_sql = nl ? (nl + 1) : "";
  return true;
}

static bool read_param_header(const uint8_t *in, size_t in_len, uint32_t *out_rows, uint32_t *out_cols, size_t *out_pos) {
  if (!in || !in_len) {
    *out_rows = 0;
    *out_cols = 0;
    *out_pos = 0;
    return true;
  }
  if (in_len < 12) return false;
  uint32_t magic = 0, rows = 0, cols = 0;
  memcpy(&magic, in, 4);
  memcpy(&rows, in + 4, 4);
  memcpy(&cols, in + 8, 4);
  if (magic != KSQLP_MAGIC) return false;
  *out_rows = rows;
  *out_cols = cols;
  *out_pos = 12;
  return true;
}

static bool bind_one_row(sqlite3_stmt *stmt, uint32_t cols, const uint8_t *in, size_t in_len, size_t *pos, const char **err_msg) {
  for (uint32_t c = 0; c < cols; c++) {
    int idx = (int)(c + 1);
    if (*pos >= in_len) { *err_msg = "SQLite 参数缓冲区截断"; return false; }
    uint8_t tag = in[(*pos)++];
    int rc = SQLITE_OK;
    if (tag == KSQL_NULL) {
      rc = sqlite3_bind_null(stmt, idx);
    } else if (tag == KSQL_INT64) {
      if (*pos + 8 > in_len) { *err_msg = "SQLite INT64 参数越界"; return false; }
      int64_t v = 0;
      memcpy(&v, in + *pos, 8);
      *pos += 8;
      rc = sqlite3_bind_int64(stmt, idx, (sqlite3_int64)v);
    } else if (tag == KSQL_FLOAT64) {
      if (*pos + 8 > in_len) { *err_msg = "SQLite FLOAT64 参数越界"; return false; }
      double v = 0;
      memcpy(&v, in + *pos, 8);
      *pos += 8;
      rc = sqlite3_bind_double(stmt, idx, v);
    } else if (tag == KSQL_TEXT) {
      if (*pos + 4 > in_len) { *err_msg = "SQLite TEXT 长度越界"; return false; }
      uint32_t slen = 0;
      memcpy(&slen, in + *pos, 4);
      *pos += 4;
      if (*pos + slen > in_len) { *err_msg = "SQLite TEXT 内容越界"; return false; }
      rc = sqlite3_bind_text(stmt, idx, (const char *)(in + *pos), (int)slen, SQLITE_STATIC);
      *pos += slen;
    } else if (tag == KSQL_BLOB) {
      if (*pos + 4 > in_len) { *err_msg = "SQLite BLOB 长度越界"; return false; }
      uint32_t blen = 0;
      memcpy(&blen, in + *pos, 4);
      *pos += 4;
      if (*pos + blen > in_len) { *err_msg = "SQLite BLOB 内容越界"; return false; }
      rc = sqlite3_bind_blob(stmt, idx, blen ? (const void *)(in + *pos) : "", (int)blen, SQLITE_STATIC);
      *pos += blen;
    } else {
      *err_msg = "未知的 SQLite 参数类型标签";
      return false;
    }
    if (rc != SQLITE_OK) {
      *err_msg = "sqlite3_bind 参数绑定失败";
      return false;
    }
  }
  return true;
}

static void m_version(KuawExtCall *call, KuawExtResult *res) {
  kuaw_ext_ok_cstr(res, call->host, sqlite3_libversion());
}

static void m_open(KuawExtCall *call, KuawExtResult *res) {
  SqliteExtState *st = (SqliteExtState *)call->ext_state;
  const char *tab = call->text ? strchr(call->text, '\t') : NULL;
  int flags_in = call->text ? atoi(call->text) : 2;
  const char *path = (tab && tab[1]) ? (tab + 1) : ":memory:";

  int slot = 0;
  for (int i = 1; i <= MAX_SQLITE_DBS; i++) {
    if (!st->dbs[i]) { slot = i; break; }
  }
  if (!slot) {
    kuaw_ext_err(res, call->host, "打开的 SQLite 数据库数量已达上限 (64)");
    return;
  }

  bool ro = (flags_in & 1) != 0;
  bool wal = (flags_in & 2) != 0;
  int sflags = ro ? SQLITE_OPEN_READONLY : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
  sflags |= SQLITE_OPEN_NOMUTEX;

  sqlite3 *db = NULL;
  int rc = sqlite3_open_v2(path, &db, sflags, NULL);
  if (rc != SQLITE_OK || !db) {
    char msg[256];
    snprintf(msg, sizeof msg, "无法打开 SQLite 数据库: %s", db ? sqlite3_errmsg(db) : "内存不足");
    if (db) sqlite3_close_v2(db);
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  sqlite3_busy_timeout(db, 5000);
  sqlite3_exec(db, "PRAGMA foreign_keys=ON; PRAGMA temp_store=MEMORY;", NULL, NULL, NULL);
  if (!ro && wal && strcmp(path, ":memory:") != 0) {
    sqlite3_exec(db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", NULL, NULL, NULL);
  }

  st->dbs[slot] = db;
  char out[128];
  int n = snprintf(out, sizeof out, "{\"dbId\":%d,\"sqliteVersion\":\"%s\"}", slot, sqlite3_libversion());
  kuaw_ext_ok_text(res, call->host, out, n > 0 ? (size_t)n : 0u);
}

static void m_close(KuawExtCall *call, KuawExtResult *res) {
  SqliteExtState *st = (SqliteExtState *)call->ext_state;
  int id = call->text ? atoi(call->text) : 0;
  if (id >= 1 && id <= MAX_SQLITE_DBS && st->dbs[id]) {
    sqlite3_close_v2(st->dbs[id]);
    st->dbs[id] = NULL;
    kuaw_ext_ok_cstr(res, call->host, "{\"closed\":true}");
  } else {
    kuaw_ext_ok_cstr(res, call->host, "{\"closed\":false}");
  }
}

static void m_exec(KuawExtCall *call, KuawExtResult *res) {
  SqliteExtState *st = (SqliteExtState *)call->ext_state;
  sqlite3 *db = NULL;
  const char *sql = NULL;
  if (!parse_db_and_sql(call, st, &db, &sql, res)) return;

  int before = sqlite3_total_changes(db);
  char *errmsg = NULL;
  int rc = sqlite3_exec(db, sql, NULL, NULL, &errmsg);
  if (rc != SQLITE_OK) {
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 执行错误: %s", errmsg ? errmsg : sqlite3_errmsg(db));
    sqlite3_free(errmsg);
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  int diff = sqlite3_total_changes(db) - before;
  long long rowid = (long long)sqlite3_last_insert_rowid(db);
  char out[128];
  int n = snprintf(out, sizeof out, "{\"changes\":%d,\"lastInsertRowid\":%lld}", diff > 0 ? diff : 0, rowid);
  kuaw_ext_ok_text(res, call->host, out, n > 0 ? (size_t)n : 0u);
}

static void m_run(KuawExtCall *call, KuawExtResult *res) {
  SqliteExtState *st = (SqliteExtState *)call->ext_state;
  sqlite3 *db = NULL;
  const char *sql = NULL;
  if (!parse_db_and_sql(call, st, &db, &sql, res)) return;

  uint32_t prows = 0, pcols = 0;
  size_t ppos = 0;
  if (!read_param_header(call->input, call->input_len, &prows, &pcols, &ppos)) {
    kuaw_ext_err(res, call->host, "SQLite 参数二进制帧头损坏");
    return;
  }

  sqlite3_stmt *stmt = NULL;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK || !stmt) {
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 编译失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  if (prows > 0 && pcols > 0) {
    const char *berr = NULL;
    if (!bind_one_row(stmt, pcols, call->input, call->input_len, &ppos, &berr)) {
      sqlite3_finalize(stmt);
      kuaw_ext_err(res, call->host, berr);
      return;
    }
  }
  int rc = sqlite3_step(stmt);
  while (rc == SQLITE_ROW) rc = sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  if (rc != SQLITE_DONE) {
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 执行失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  int changes = sqlite3_changes(db);
  long long rowid = (long long)sqlite3_last_insert_rowid(db);
  char out[128];
  int n = snprintf(out, sizeof out, "{\"changes\":%d,\"lastInsertRowid\":%lld}", changes, rowid);
  kuaw_ext_ok_text(res, call->host, out, n > 0 ? (size_t)n : 0u);
}

static void m_batch(KuawExtCall *call, KuawExtResult *res) {
  SqliteExtState *st = (SqliteExtState *)call->ext_state;
  sqlite3 *db = NULL;
  const char *sql = NULL;
  if (!parse_db_and_sql(call, st, &db, &sql, res)) return;

  uint32_t prows = 0, pcols = 0;
  size_t ppos = 0;
  if (!read_param_header(call->input, call->input_len, &prows, &pcols, &ppos)) {
    kuaw_ext_err(res, call->host, "SQLite 批量参数帧头损坏");
    return;
  }
  uint64_t t0 = call->host->now_ns();
  if (prows == 0) {
    kuaw_ext_ok_cstr(res, call->host, "{\"changes\":0,\"rows\":0,\"durationMs\":0}");
    return;
  }

  bool auto_tx = sqlite3_get_autocommit(db) != 0;
  if (auto_tx && sqlite3_exec(db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK) {
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 开启批量事务失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }

  sqlite3_stmt *stmt = NULL;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK || !stmt) {
    if (auto_tx) sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 批量语句编译失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }

  int before = sqlite3_total_changes(db);
  for (uint32_t r = 0; r < prows; r++) {
    const char *berr = NULL;
    if (pcols > 0 && !bind_one_row(stmt, pcols, call->input, call->input_len, &ppos, &berr)) {
      sqlite3_finalize(stmt);
      if (auto_tx) sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
      kuaw_ext_err(res, call->host, berr);
      return;
    }
    int rc = sqlite3_step(stmt);
    while (rc == SQLITE_ROW) rc = sqlite3_step(stmt);
    if (rc != SQLITE_DONE) {
      char msg[512];
      snprintf(msg, sizeof msg, "SQLite 批量第 %u 行执行失败: %s", r, sqlite3_errmsg(db));
      sqlite3_finalize(stmt);
      if (auto_tx) sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
      kuaw_ext_err(res, call->host, msg);
      return;
    }
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
  }
  sqlite3_finalize(stmt);

  if (auto_tx && sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) != SQLITE_OK) {
    sqlite3_exec(db, "ROLLBACK;", NULL, NULL, NULL);
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 提交批量事务失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }

  int diff = sqlite3_total_changes(db) - before;
  double ms = (double)(call->host->now_ns() - t0) / 1e6;
  char out[160];
  int n = snprintf(out, sizeof out, "{\"changes\":%d,\"rows\":%u,\"durationMs\":%.3f}", diff > 0 ? diff : 0, prows, ms);
  kuaw_ext_ok_text(res, call->host, out, n > 0 ? (size_t)n : 0u);
}

static size_t b64_enc_inline(const uint8_t *src, size_t len, char *dst) {
  static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t o = 0, i = 0;
  for (; i + 2 < len; i += 3) {
    uint32_t v = ((uint32_t)src[i] << 16) | ((uint32_t)src[i + 1] << 8) | src[i + 2];
    dst[o++] = tbl[(v >> 18) & 63];
    dst[o++] = tbl[(v >> 12) & 63];
    dst[o++] = tbl[(v >> 6) & 63];
    dst[o++] = tbl[v & 63];
  }
  if (i < len) {
    uint32_t v = (uint32_t)src[i] << 16;
    if (i + 1 < len) v |= (uint32_t)src[i + 1] << 8;
    dst[o++] = tbl[(v >> 18) & 63];
    dst[o++] = tbl[(v >> 12) & 63];
    dst[o++] = (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
    dst[o++] = '=';
  }
  dst[o] = 0;
  return o;
}

static void m_query_json(KuawExtCall *call, KuawExtResult *res) {
  SqliteExtState *st = (SqliteExtState *)call->ext_state;
  sqlite3 *db = NULL;
  const char *sql = NULL;
  if (!parse_db_and_sql(call, st, &db, &sql, res)) return;

  uint32_t prows = 0, pcols = 0;
  size_t ppos = 0;
  if (!read_param_header(call->input, call->input_len, &prows, &pcols, &ppos)) {
    kuaw_ext_err(res, call->host, "SQLite 查询参数帧头损坏");
    return;
  }

  sqlite3_stmt *stmt = NULL;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK || !stmt) {
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 查询编译失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  if (prows > 0 && pcols > 0) {
    const char *berr = NULL;
    if (!bind_one_row(stmt, pcols, call->input, call->input_len, &ppos, &berr)) {
      sqlite3_finalize(stmt);
      kuaw_ext_err(res, call->host, berr);
      return;
    }
  }

  int ncols = sqlite3_column_count(stmt);
  DynBuf b;
  dbuf_init(&b, call->host, 512);
  dbuf_puts(&b, "{\"columns\":[");
  for (int c = 0; c < ncols; c++) {
    if (c) dbuf_putc(&b, ',');
    const char *cn = sqlite3_column_name(stmt, c);
    dbuf_put_json_str(&b, cn ? cn : "", cn ? strlen(cn) : 0u);
  }
  dbuf_puts(&b, "],\"rows\":[");

  uint32_t rcount = 0;
  int rc;
  while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
    if (rcount++) dbuf_putc(&b, ',');
    dbuf_putc(&b, '[');
    for (int c = 0; c < ncols; c++) {
      if (c) dbuf_putc(&b, ',');
      int tp = sqlite3_column_type(stmt, c);
      if (tp == SQLITE_NULL) {
        dbuf_puts(&b, "null");
      } else if (tp == SQLITE_INTEGER) {
        char num[32];
        int nl = snprintf(num, sizeof num, "%lld", (long long)sqlite3_column_int64(stmt, c));
        dbuf_put(&b, num, nl > 0 ? (size_t)nl : 1u);
      } else if (tp == SQLITE_FLOAT) {
        double fv = sqlite3_column_double(stmt, c);
        if (!isfinite(fv)) dbuf_puts(&b, "null");
        else {
          char num[48];
          int nl = snprintf(num, sizeof num, "%.17g", fv);
          dbuf_put(&b, num, nl > 0 ? (size_t)nl : 1u);
        }
      } else if (tp == SQLITE_TEXT) {
        const char *tx = (const char *)sqlite3_column_text(stmt, c);
        int tl = sqlite3_column_bytes(stmt, c);
        dbuf_put_json_str(&b, tx ? tx : "", tl > 0 ? (size_t)tl : 0u);
      } else {
        const uint8_t *bl = (const uint8_t *)sqlite3_column_blob(stmt, c);
        int blen = sqlite3_column_bytes(stmt, c);
        size_t b64_cap = (((size_t)(blen > 0 ? blen : 0) + 2u) / 3u) * 4u + 1u;
        char *b64 = (char *)malloc(b64_cap);
        dbuf_puts(&b, "{\"$blob\":\"");
        if (b64) {
          size_t en = (bl && blen > 0) ? b64_enc_inline(bl, (size_t)blen, b64) : 0u;
          dbuf_put(&b, b64, en);
          free(b64);
        }
        dbuf_puts(&b, "\"}");
      }
    }
    dbuf_putc(&b, ']');
  }
  sqlite3_finalize(stmt);

  if (rc != SQLITE_DONE) {
    dbuf_free(&b);
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 查询步进失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  dbuf_puts(&b, "]}");
  if (b.oom) {
    dbuf_free(&b);
    kuaw_ext_err(res, call->host, "SQLite 查询结果内存不足");
    return;
  }
  dbuf_putc(&b, '\0');
  res->ok = true;
  res->text = (char *)b.data;
  res->text_len = b.len - 1u;
  res->text_free = kuaw_ext_std_free;
  res->text_opaque = NULL;
}

static void m_query_binary(KuawExtCall *call, KuawExtResult *res) {
  SqliteExtState *st = (SqliteExtState *)call->ext_state;
  sqlite3 *db = NULL;
  const char *sql = NULL;
  if (!parse_db_and_sql(call, st, &db, &sql, res)) return;

  uint32_t prows = 0, pcols = 0;
  size_t ppos = 0;
  if (!read_param_header(call->input, call->input_len, &prows, &pcols, &ppos)) {
    kuaw_ext_err(res, call->host, "SQLite 二进制查询参数帧头损坏");
    return;
  }

  sqlite3_stmt *stmt = NULL;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK || !stmt) {
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 查询编译失败: %s", sqlite3_errmsg(db));
    kuaw_ext_err(res, call->host, msg);
    return;
  }
  if (prows > 0 && pcols > 0) {
    const char *berr = NULL;
    if (!bind_one_row(stmt, pcols, call->input, call->input_len, &ppos, &berr)) {
      sqlite3_finalize(stmt);
      kuaw_ext_err(res, call->host, berr);
      return;
    }
  }

  uint32_t ncols = (uint32_t)sqlite3_column_count(stmt);
  DynBuf b;
  dbuf_init(&b, call->host, 1024);
  dbuf_put_u32(&b, KSQL_MAGIC);
  dbuf_put_u32(&b, 0u); // row_count 占位，结束时回填到偏移 4
  dbuf_put_u32(&b, ncols);

  for (uint32_t c = 0; c < ncols; c++) {
    const char *cn = sqlite3_column_name(stmt, (int)c);
    uint32_t clen = cn ? (uint32_t)strlen(cn) : 0u;
    dbuf_put_u32(&b, clen);
    if (clen) dbuf_put(&b, cn, clen);
  }

  uint32_t rcount = 0;
  int rc;
  while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
    rcount++;
    for (uint32_t c = 0; c < ncols; c++) {
      int tp = sqlite3_column_type(stmt, (int)c);
      if (tp == SQLITE_NULL) {
        dbuf_put_u8(&b, KSQL_NULL);
      } else if (tp == SQLITE_INTEGER) {
        dbuf_put_u8(&b, KSQL_INT64);
        dbuf_put_i64(&b, (int64_t)sqlite3_column_int64(stmt, (int)c));
      } else if (tp == SQLITE_FLOAT) {
        dbuf_put_u8(&b, KSQL_FLOAT64);
        dbuf_put_f64(&b, sqlite3_column_double(stmt, (int)c));
      } else if (tp == SQLITE_TEXT) {
        const char *tx = (const char *)sqlite3_column_text(stmt, (int)c);
        int tl = sqlite3_column_bytes(stmt, (int)c);
        uint32_t ul = tl > 0 ? (uint32_t)tl : 0u;
        dbuf_put_u8(&b, KSQL_TEXT);
        dbuf_put_u32(&b, ul);
        if (ul && tx) dbuf_put(&b, tx, ul);
      } else {
        const uint8_t *bl = (const uint8_t *)sqlite3_column_blob(stmt, (int)c);
        int blen = sqlite3_column_bytes(stmt, (int)c);
        uint32_t ul = blen > 0 ? (uint32_t)blen : 0u;
        dbuf_put_u8(&b, KSQL_BLOB);
        dbuf_put_u32(&b, ul);
        if (ul && bl) dbuf_put(&b, bl, ul);
      }
    }
  }
  sqlite3_finalize(stmt);

  if (rc != SQLITE_DONE || b.oom) {
    dbuf_free(&b);
    char msg[512];
    snprintf(msg, sizeof msg, "SQLite 二进制查询失败: %s", rc != SQLITE_DONE ? sqlite3_errmsg(db) : "内存不足");
    kuaw_ext_err(res, call->host, msg);
    return;
  }

  memcpy(b.data + 4, &rcount, 4);
  // 直接将 C 堆缓冲区所有权移交给 JS ArrayBuffer（0 memcpy）
  kuaw_ext_ok_buffer(res, b.data, b.len, kuaw_ext_std_free, NULL);
}

static const KuawExtMethod SQLITE_METHODS[] = {
  {"version", m_version, KUAW_EXT_SYNC},
  {"open", m_open, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"close", m_close, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"exec", m_exec, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"run", m_run, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"batch", m_batch, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"query", m_query_json, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
  {"queryBinary", m_query_binary, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
};

static const KuawExtensionV1 SQLITE_EXT = {
  KUAW_EXT_ABI_V1,
  "sqlite",
  "3.49.1",
  sqlite_ext_init,
  sqlite_ext_cleanup,
  SQLITE_METHODS,
  sizeof SQLITE_METHODS / sizeof *SQLITE_METHODS,
};

const KuawExtensionV1 *kuaw_ext_sqlite(void) { return &SQLITE_EXT; }
