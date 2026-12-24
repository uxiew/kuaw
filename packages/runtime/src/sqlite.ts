// 官方可选 SQLite 社区引擎强类型 SDK（对接 ext-sqlite，需 kuaw build --ext sqlite 或 kuaw dev --ext sqlite）：
// - 所有 SQL 执行、批量预处理事务（batch）与百万行分析查询均在独立后台 C Worker 线程运行，UI 主线程 120Hz 滚动零阻塞；
// - 参数走 KSQLP 二进制协议直传（保留整数/浮点/UTF-8/原始 BLOB 精确类型），结果默认走 KSQL 零拷贝 ArrayBuffer 二进制解码（BLOB 直接映射为 Uint8Array 视图）。
import { callExtension, callExtensionSync } from './ext.ts';

const KSQL_MAGIC = 0x4c51534b; // "KSQL"
const KSQLP_MAGIC = 0x504c5153; // "SQLP"

const TAG_NULL = 0;
const TAG_INT64 = 1;
const TAG_FLOAT64 = 2;
const TAG_TEXT = 3;
const TAG_BLOB = 4;

export type SqlValue = null | boolean | number | bigint | string | Uint8Array | ArrayBuffer;

export interface SqliteOpenOptions {
  /** 以只读模式打开数据库（默认 false） */
  readOnly?: boolean;
  /** 文件数据库是否默认启用 WAL 并发读写模式（默认 true） */
  wal?: boolean;
}

export interface SqliteRunResult {
  readonly changes: number;
  readonly lastInsertRowid: number;
}

export interface SqliteBatchResult {
  readonly changes: number;
  readonly rows: number;
  readonly durationMs: number;
}

const enc = new TextEncoder();
const dec = new TextDecoder();

export function encodeSqlParams(rows: readonly (readonly SqlValue[])[]): Uint8Array | null {
  if (!rows.length) return null;
  const cols = rows[0]?.length ?? 0;
  if (!cols) return null;

  let cap = 12 + rows.length * cols * 9;
  let buf = new Uint8Array(cap);
  let dv = new DataView(buf.buffer);
  let p = 12;

  const ensure = (need: number) => {
    if (p + need <= buf.byteLength) return;
    let next = buf.byteLength * 2;
    while (next < p + need) next *= 2;
    const nb = new Uint8Array(next);
    nb.set(buf.subarray(0, p));
    buf = nb;
    dv = new DataView(buf.buffer);
  };

  dv.setUint32(0, KSQLP_MAGIC, true);
  dv.setUint32(4, rows.length >>> 0, true);
  dv.setUint32(8, cols >>> 0, true);

  for (let r = 0; r < rows.length; r++) {
    const row = rows[r]!;
    for (let c = 0; c < cols; c++) {
      const v = row[c] ?? null;
      if (v === null) {
        ensure(1);
        buf[p++] = TAG_NULL;
      } else if (typeof v === 'boolean') {
        ensure(9);
        buf[p++] = TAG_INT64;
        dv.setBigInt64(p, v ? 1n : 0n, true);
        p += 8;
      } else if (typeof v === 'bigint') {
        ensure(9);
        buf[p++] = TAG_INT64;
        dv.setBigInt64(p, v, true);
        p += 8;
      } else if (typeof v === 'number') {
        if (!Number.isFinite(v)) {
          ensure(1);
          buf[p++] = TAG_NULL;
        } else if (Number.isSafeInteger(v) && !Object.is(v, -0)) {
          ensure(9);
          buf[p++] = TAG_INT64;
          dv.setBigInt64(p, BigInt(v), true);
          p += 8;
        } else {
          ensure(9);
          buf[p++] = TAG_FLOAT64;
          dv.setFloat64(p, v, true);
          p += 8;
        }
      } else if (typeof v === 'string') {
        const tb = enc.encode(v);
        ensure(5 + tb.byteLength);
        buf[p++] = TAG_TEXT;
        dv.setUint32(p, tb.byteLength >>> 0, true);
        p += 4;
        buf.set(tb, p);
        p += tb.byteLength;
      } else {
        const bb = v instanceof Uint8Array ? v : new Uint8Array(v);
        ensure(5 + bb.byteLength);
        buf[p++] = TAG_BLOB;
        dv.setUint32(p, bb.byteLength >>> 0, true);
        p += 4;
        buf.set(bb, p);
        p += bb.byteLength;
      }
    }
  }
  return buf.subarray(0, p);
}

/** KSQL v1 零拷贝二进制结果集解码器（BLOB 列直接返回底层 ArrayBuffer 的零拷贝 Uint8Array 切片） */
export class SqliteBinaryTable {
  readonly buffer: ArrayBuffer;
  readonly rowCount: number;
  readonly columnCount: number;
  readonly columns: readonly string[];
  private readonly dataOffset: number;

  constructor(buffer: ArrayBuffer) {
    if (buffer.byteLength < 12) throw Error('KSQL 二进制结果帧过短');
    const dv = new DataView(buffer);
    if (dv.getUint32(0, true) !== KSQL_MAGIC) throw Error('KSQL 二进制结果魔数不匹配');
    this.buffer = buffer;
    this.rowCount = dv.getUint32(4, true);
    this.columnCount = dv.getUint32(8, true);

    const cols: string[] = [];
    let p = 12;
    for (let c = 0; c < this.columnCount; c++) {
      const len = dv.getUint32(p, true);
      p += 4;
      cols.push(len ? dec.decode(new Uint8Array(buffer, p, len)) : '');
      p += len;
    }
    this.columns = cols;
    this.dataOffset = p;
  }

  get byteLength(): number {
    return this.buffer.byteLength;
  }

  private readCell(dv: DataView, u8: Uint8Array, posRef: { p: number }): null | number | bigint | string | Uint8Array {
    const tag = u8[posRef.p++]!;
    if (tag === TAG_NULL) return null;
    if (tag === TAG_INT64) {
      const bi = dv.getBigInt64(posRef.p, true);
      posRef.p += 8;
      return bi >= -9007199254740991n && bi <= 9007199254740991n ? Number(bi) : bi;
    }
    if (tag === TAG_FLOAT64) {
      const fv = dv.getFloat64(posRef.p, true);
      posRef.p += 8;
      return fv;
    }
    const len = dv.getUint32(posRef.p, true);
    posRef.p += 4;
    const start = posRef.p;
    posRef.p += len;
    if (tag === TAG_TEXT) return len ? dec.decode(new Uint8Array(this.buffer, start, len)) : '';
    if (tag === TAG_BLOB) return new Uint8Array(this.buffer, start, len);
    throw Error(`未知的 KSQL 单元格类型标签: ${tag}`);
  }

  rows(): (null | number | bigint | string | Uint8Array)[][] {
    const dv = new DataView(this.buffer);
    const u8 = new Uint8Array(this.buffer);
    const posRef = { p: this.dataOffset };
    const out: (null | number | bigint | string | Uint8Array)[][] = new Array(this.rowCount);
    for (let r = 0; r < this.rowCount; r++) {
      const row = new Array(this.columnCount);
      for (let c = 0; c < this.columnCount; c++) row[c] = this.readCell(dv, u8, posRef);
      out[r] = row;
    }
    return out;
  }

  toObjects<T = Record<string, unknown>>(): T[] {
    const dv = new DataView(this.buffer);
    const u8 = new Uint8Array(this.buffer);
    const posRef = { p: this.dataOffset };
    const cols = this.columns;
    const out: T[] = new Array(this.rowCount);
    for (let r = 0; r < this.rowCount; r++) {
      const obj: Record<string, unknown> = {};
      for (let c = 0; c < cols.length; c++) obj[cols[c]!] = this.readCell(dv, u8, posRef);
      out[r] = obj as T;
    }
    return out;
  }
}

export interface SqliteDatabase {
  readonly id: number;
  readonly path: string;
  readonly sqliteVersion: string;
  exec(sql: string): Promise<SqliteRunResult>;
  run(sql: string, params?: readonly SqlValue[]): Promise<SqliteRunResult>;
  batch(sql: string, rows: readonly (readonly SqlValue[])[]): Promise<SqliteBatchResult>;
  query<T = Record<string, unknown>>(sql: string, params?: readonly SqlValue[]): Promise<T[]>;
  queryBinary(sql: string, params?: readonly SqlValue[]): Promise<SqliteBinaryTable>;
  queryJson(sql: string, params?: readonly SqlValue[]): Promise<{ columns: string[]; rows: unknown[][] }>;
  transaction<R>(fn: () => Promise<R>): Promise<R>;
  close(): Promise<boolean>;
}

/** 同步读取已编入 SQLite 引擎版本号（如 "3.49.1"） */
export function sqliteVersion(): string {
  return callExtensionSync('sqlite', 'version').text;
}

/** 在独立后台 C Worker 线程打开或创建 SQLite 数据库（默认 ':memory:' 内存库，文件库默认开启 WAL 模式） */
export async function openDatabase(path = ':memory:', options?: SqliteOpenOptions): Promise<SqliteDatabase> {
  const flags = (options?.readOnly ? 1 : 0) | ((options?.wal ?? true) ? 2 : 0);
  const res = await callExtension('sqlite', 'open', `${flags}\t${path}`);
  const meta = JSON.parse(res.text) as { dbId: number; sqliteVersion: string };
  let closed = false;

  const ensureOpen = () => {
    if (closed) throw Error(`SQLite 数据库已关闭: ${path}`);
  };

  const db: SqliteDatabase = {
    id: meta.dbId,
    path,
    sqliteVersion: meta.sqliteVersion,
    async exec(sql: string): Promise<SqliteRunResult> {
      ensureOpen();
      const r = await callExtension('sqlite', 'exec', `${meta.dbId}\n${sql}`);
      return JSON.parse(r.text) as SqliteRunResult;
    },
    async run(sql: string, params?: readonly SqlValue[]): Promise<SqliteRunResult> {
      ensureOpen();
      const input = params?.length ? encodeSqlParams([params]) : null;
      const r = await callExtension('sqlite', 'run', `${meta.dbId}\n${sql}`, { input });
      return JSON.parse(r.text) as SqliteRunResult;
    },
    async batch(sql: string, rows: readonly (readonly SqlValue[])[]): Promise<SqliteBatchResult> {
      ensureOpen();
      if (!rows.length) return { changes: 0, rows: 0, durationMs: 0 };
      const input = encodeSqlParams(rows);
      const r = await callExtension('sqlite', 'batch', `${meta.dbId}\n${sql}`, { input });
      return JSON.parse(r.text) as SqliteBatchResult;
    },
    async queryBinary(sql: string, params?: readonly SqlValue[]): Promise<SqliteBinaryTable> {
      ensureOpen();
      const input = params?.length ? encodeSqlParams([params]) : null;
      const r = await callExtension('sqlite', 'queryBinary', `${meta.dbId}\n${sql}`, { input });
      if (!r.buffer) throw Error('SQLite queryBinary 未返回二进制结果帧');
      return new SqliteBinaryTable(r.buffer);
    },
    async query<T = Record<string, unknown>>(sql: string, params?: readonly SqlValue[]): Promise<T[]> {
      const tbl = await db.queryBinary(sql, params);
      return tbl.toObjects<T>();
    },
    async queryJson(sql: string, params?: readonly SqlValue[]): Promise<{ columns: string[]; rows: unknown[][] }> {
      ensureOpen();
      const input = params?.length ? encodeSqlParams([params]) : null;
      const r = await callExtension('sqlite', 'query', `${meta.dbId}\n${sql}`, { input });
      return JSON.parse(r.text) as { columns: string[]; rows: unknown[][] };
    },
    async transaction<R>(fn: () => Promise<R>): Promise<R> {
      ensureOpen();
      await db.exec('BEGIN IMMEDIATE;');
      try {
        const out = await fn();
        await db.exec('COMMIT;');
        return out;
      } catch (e) {
        try { await db.exec('ROLLBACK;'); } catch {}
        throw e;
      }
    },
    async close(): Promise<boolean> {
      if (closed) return false;
      closed = true;
      const r = await callExtension('sqlite', 'close', String(meta.dbId));
      return Boolean((JSON.parse(r.text) as { closed: boolean }).closed);
    },
  };
  return db;
}
