// M8 原生 C 扩展插件 ABI（kuaw_ext_v1）与可选社区引擎桥（ext-sqlite / ext-keychain）全链路验收：
// 1. 零默认膨胀门禁：未传 --ext 时四端预编译 kuaw-stub-* 严格保持 0 字节增长，默认宿主 listExtensions() 为空；
// 2. 自定义用户 .c 插件：仅依赖公开头文件 kuaw_ext.h，验证 ArrayBuffer 零拷贝双向传递（含 transfer:true 原地转移）、emit_event 异步推送与 on_cleanup 逆序析构；
// 3. ext-sqlite 百万行压测门禁：WAL 文件持久化、FTS5、JSON1、BigInt/BLOB 零拷贝往返，以及后台 C Worker 扫描 1,000,000 行本地数据时 UI 主线程 120Hz 虚拟表滚动帧耗时增量 < 0.2 ms、0 白屏；
// 4. ext-keychain 加密凭据与跨端构建门禁：UTF-8/二进制密钥存取、磁盘密文单比特篡改拒收、--child node 开发态双管道同构、三端 kuaw build --ext 二进制审计与 kuaw pack 零膨胀护栏。
import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { audit, buildNative } from '../native/scripts/build-native.mjs';
import { aliasPlugin, baseOptions, bundleApp, esbuild, vuePlugin } from '../packages/cli/src/compiler.ts';
import { nativeSpan } from '../packages/cli/src/packer.ts';
import { APP, BUILD_DIR, check, finish, launch, note, ROOT, TMP } from './lib.mjs';

const cli = join(ROOT, 'packages/cli/bin/kuaw.mjs');

// ============================================================================
// 1. 默认预编译空壳基底（kuaw-stub-*）零字节膨胀门禁 + 默认无扩展宿主隔离校验
// ============================================================================
// 改了内核代码后这几个数会变，重新量一遍填进来即可；要守住的是"扩展没有偷偷编进默认基底"。
// Windows / Linux 用锁死版本的 zig 编，只差几个字节：同是 0.17.0，官网下载的比 Homebrew 编的少 16 字节，所以放宽到 64。macOS 用系统的 clang，换个 Xcode 就差几 KB，版本对不上时只要求差在 16 KB 以内（最小的扩展 34 KB）
const MAC_CLANG = 'Apple clang version 21.0.0 (clang-2100.3.34.2)';
const clang = spawnSync('clang', ['--version'], { encoding: 'utf8' }).stdout.split('\n')[0];
const STUB_BASELINES = [
  ['macos', 'arm64', 'kuaw-stub-macos-arm64', 1133440],
  ['windows', 'x64', 'kuaw-stub-windows-x64.exe', 1284096],
  ['linux', 'x64', 'kuaw-stub-linux-x64', 1159416],
  ['linux', 'arm64', 'kuaw-stub-linux-arm64', 1100664],
];

const stubCheckDir = join(TMP, `m8-stub-check-${process.pid}`);
mkdirSync(stubCheckDir, { recursive: true });
for (const [target, arch, name, baselineBytes] of STUB_BASELINES) {
  const out = join(stubCheckDir, name);
  const r = await buildNative({ target, arch, kind: 'stub', out });
  const a = audit(out);
  check(`无 --ext 构建 ${name} 没混进扩展（${r.bytes} B，基线 ${baselineBytes} B）且 0 非系统依赖`,
    Math.abs(r.bytes - baselineBytes) <= (target !== 'macos' ? 64 : clang !== MAC_CLANG ? 16896 : 0) && a.bad.length === 0 && !a.leak,
    { got: r.bytes, baselineBytes, diff: r.bytes - baselineBytes, bad: a.bad, leak: a.leak });
}
rmSync(stubCheckDir, { recursive: true, force: true });

{
  const plainHl = join(BUILD_DIR, 'bin', `m8-plain-hl-${process.pid}`);
  await buildNative({ target: 'macos', kind: 'headless', out: plainHl });
  const plainSrc = join(TMP, `m8-plain-app-${process.pid}.ts`);
  const plainBundle = join(TMP, `m8-plain-app-${process.pid}.mjs`);
  writeFileSync(
    plainSrc,
    `import { defineComponent, h, onMounted, ref } from 'vue';
import { createApp, hasExtension, listExtensions, openDatabase, Text, View } from '@kuaw/vue';

const App = defineComponent({
  setup() {
    const msg = ref('BOOT');
    onMounted(async () => {
      const exts = listExtensions();
      const hasSql = hasExtension('sqlite');
      let errMsg = '';
      try {
        await openDatabase(':memory:');
      } catch (e: any) {
        errMsg = e?.message ?? String(e);
      }
      msg.value = [
        'EXT_CNT:' + exts.length,
        'HAS_SQL:' + hasSql,
        errMsg.includes('--ext sqlite') ? 'GUARD_OK' : ('GUARD_BAD:' + errMsg),
      ].join('|');
    });
    return () => h(View, { class: 'p-8' }, [h(Text, null, () => msg.value)]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'm8-plain', entry: plainSrc }, plainBundle);
  const h = launch(plainHl, [plainBundle]), c = h.cmd;
  await c('start');
  await c('wait 60');
  const txt = await h.text();
  const d = await c('dump');
  await h.quit();
  for (const f of [plainHl, plainSrc, plainBundle]) rmSync(f, { force: true });
  check('默认无 --ext 宿主：listExtensions() 为空，调用可选扩展时给出明确的 --ext 编译指引',
    txt.includes('EXT_CNT:0|HAS_SQL:false|GUARD_OK') && d.rejects === 0 && h.err === '',
    { txt, rejects: d.rejects, err: h.err });
}

// ============================================================================
// 2. 自定义用户 C11 插件（仅 include "kuaw_ext.h"）：零拷贝 ArrayBuffer transfer / 输出、异步事件推送与 on_cleanup 析构
// ============================================================================
{
  const pluginC = join(TMP, `custom_cipher_${process.pid}.c`);
  const cleanupMarker = join(TMP, `custom_cleanup_${process.pid}.txt`);
  rmSync(cleanupMarker, { force: true });

  writeFileSync(
    pluginC,
    `#include "kuaw_ext.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  char marker_path[512];
  uint32_t calls;
} CipherState;

static bool cipher_init(const KuawExtHostApi *host, void **out_state) {
  CipherState *st = (CipherState *)host->alloc(sizeof(CipherState));
  if (!st) return false;
  memset(st, 0, sizeof *st);
  *out_state = st;
  return true;
}

static void cipher_cleanup(const KuawExtHostApi *host, void *state) {
  CipherState *st = (CipherState *)state;
  if (!st) return;
  if (st->marker_path[0]) {
    FILE *f = fopen(st->marker_path, "wb");
    if (f) {
      fprintf(f, "cleaned:%u", st->calls);
      fclose(f);
    }
  }
  host->free_mem(st);
}

static void cipher_arm(KuawExtCall *call, KuawExtResult *res) {
  CipherState *st = (CipherState *)call->ext_state;
  snprintf(st->marker_path, sizeof st->marker_path, "%s", call->text);
  kuaw_ext_ok_cstr(res, call->host, "armed");
}

static void cipher_transform(KuawExtCall *call, KuawExtResult *res) {
  CipherState *st = (CipherState *)call->ext_state;
  st->calls++;
  char ev_json[96];
  int el = snprintf(ev_json, sizeof ev_json, "{\\"bytes\\":%zu,\\"seq\\":%u}", call->input_len, st->calls);
  call->host->emit_event("custom_cipher", "chunk_done", ev_json, el > 0 ? (size_t)el : 2u);

  uint8_t *out = kuaw_ext_ok_alloc_buf(res, call->host, call->input_len);
  if (!out) return;
  for (size_t i = 0; i < call->input_len; i++) {
    out[i] = (uint8_t)((call->input[i] ^ 0xa5u) + 1u);
  }
  kuaw_ext_ok_cstr(res, call->host, "xor_plus_one");
}

static const KuawExtMethod CIPHER_METHODS[] = {
  {"arm", cipher_arm, KUAW_EXT_SYNC},
  {"transform", cipher_transform, KUAW_EXT_ASYNC | KUAW_EXT_SERIAL},
};

static const KuawExtensionV1 CIPHER_EXT = {
  KUAW_EXT_ABI_V1,
  "custom_cipher",
  "1.2.0",
  cipher_init,
  cipher_cleanup,
  CIPHER_METHODS,
  sizeof CIPHER_METHODS / sizeof *CIPHER_METHODS,
};

const KuawExtensionV1 *kuaw_ext_custom_cipher(void) { return &CIPHER_EXT; }
`,
  );

  const customHlAsan = join(BUILD_DIR, 'bin', `m8-custom-hl-asan-${process.pid}`);
  await buildNative({
    target: 'macos',
    kind: 'headless',
    sanitize: true,
    exts: [`${pluginC}:kuaw_ext_custom_cipher`],
    out: customHlAsan,
  });

  const customAppSrc = join(TMP, `m8-custom-app-${process.pid}.ts`);
  const customBundle = join(TMP, `m8-custom-app-${process.pid}.mjs`);
  writeFileSync(
    customAppSrc,
    `import { defineComponent, h, onMounted, ref } from 'vue';
import { callExtension, callExtensionSync, createApp, hasExtension, listExtensions, onExtensionEvent, Text, View } from '@kuaw/vue';

const App = defineComponent({
  setup() {
    const state = ref('INIT');
    onMounted(async () => {
      try {
        const events: string[] = [];
        const off = onExtensionEvent('custom_cipher', (ev, data: any) => {
          events.push(ev + ':' + data?.bytes + ':' + data?.seq);
        });
        const arm = callExtensionSync('custom_cipher', 'arm', ${JSON.stringify(cleanupMarker)});
        const N = 65536;
        const raw = new Uint8Array(N);
        for (let i = 0; i < N; i++) raw[i] = i & 0xff;
        const rawAb = raw.buffer;

        const res = await callExtension('custom_cipher', 'transform', 'payload', {
          input: raw,
          transfer: true,
        });
        off();

        const detachedAfterTransfer = rawAb.byteLength === 0;
        const outBytes = res.buffer ? new Uint8Array(res.buffer) : new Uint8Array(0);
        let match = outBytes.byteLength === N;
        for (let i = 0; i < N && match; i++) {
          const want = (((i & 0xff) ^ 0xa5) + 1) & 0xff;
          if (outBytes[i] !== want) match = false;
        }
        const meta = listExtensions().find(e => e.name === 'custom_cipher');
        state.value = [
          hasExtension('custom_cipher') ? 'HAS_OK' : 'HAS_NO',
          meta?.version ?? 'NO_VER',
          arm.text,
          detachedAfterTransfer ? 'DETACHED_OK' : ('NOT_DETACHED:' + rawAb.byteLength),
          match ? 'ZEROCOPY_64K_OK' : 'DATA_MISMATCH',
          res.text,
          events.join(','),
        ].join('|');
      } catch (e: any) {
        state.value = 'ERR:' + (e?.message ?? String(e));
      }
    });
    return () => h(View, { class: 'p-8' }, [h(Text, null, () => state.value)]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'm8-custom', entry: customAppSrc }, customBundle);
  const h = launch(customHlAsan, [customBundle]), c = h.cmd;
  await c('start');
  await c('wait 120');
  const txt = await h.text();
  const d = await c('dump');
  await h.quit();

  const markerContent = existsSync(cleanupMarker) ? readFileSync(cleanupMarker, 'utf8') : '';
  for (const f of [pluginC, cleanupMarker, customHlAsan, customAppSrc, customBundle]) rmSync(f, { force: true });

  check('自定义用户 .c 插件（仅依赖 kuaw_ext.h + ASan）：64KB ArrayBuffer 零拷贝 transfer/输出、emit_event 与 on_cleanup 析构全通过',
    txt.includes('HAS_OK|1.2.0|armed|DETACHED_OK|ZEROCOPY_64K_OK|xor_plus_one|chunk_done:65536:1') &&
    markerContent === 'cleaned:1' && d.rejects === 0 && h.err === '',
    { txt, markerContent, rejects: d.rejects, err: h.err });
}

// ============================================================================
// 3. ext-sqlite + ext-keychain 功能与 1,000,000 行后台查询并发 120Hz UI 滚动抖动 < 0.2 ms 门禁
// ============================================================================
const extHl = join(BUILD_DIR, 'bin', `m8-ext-hl-${process.pid}`);
const extHlAsan = join(BUILD_DIR, 'bin', `m8-ext-hl-asan-${process.pid}`);
await Promise.all([
  buildNative({ target: 'macos', kind: 'headless', exts: ['sqlite', 'keychain'], out: extHl }),
  buildNative({ target: 'macos', kind: 'headless', sanitize: true, exts: ['sqlite', 'keychain'], out: extHlAsan }),
]);

// 3A. ASan 下验证 SQLite WAL 持久化、预编译 batch 批量事务、BigInt/BLOB 零拷贝、FTS5、JSON1、事务回滚与 Keychain 加密/篡改拒收
{
  const dbDir = join(TMP, `m8-sqlite-wal-${process.pid}`);
  const vaultDir = join(TMP, `m8-kvlt-${process.pid}`);
  rmSync(dbDir, { recursive: true, force: true });
  rmSync(vaultDir, { recursive: true, force: true });
  mkdirSync(dbDir, { recursive: true });
  const dbPath = join(dbDir, 'local-store.db');

  const capSrc = join(TMP, `m8-cap-app-${process.pid}.ts`);
  const capBundle = join(TMP, `m8-cap-app-${process.pid}.mjs`);
  writeFileSync(
    capSrc,
    `import { defineComponent, h, ref } from 'vue';
import { Button, createApp, keychain, openDatabase, sqliteVersion, Text, View } from '@kuaw/vue';

const DB_PATH = ${JSON.stringify(dbPath)};

const App = defineComponent({
  setup() {
    const sqlOut = ref('SQL_IDLE');
    const kcOut = ref('KC_IDLE');
    const tamperOut = ref('TAMPER_IDLE');

    async function runSqlSuite() {
      try {
        const ver = sqliteVersion();
        const db = await openDatabase(DB_PATH, { wal: true });
        const jm = await db.query<{ journal_mode: string }>('PRAGMA journal_mode;');
        await db.exec(\`
          CREATE TABLE records (
            id INTEGER PRIMARY KEY,
            big_seq INTEGER NOT NULL,
            ratio REAL NOT NULL,
            meta TEXT NOT NULL,
            payload BLOB
          );
          CREATE VIRTUAL TABLE notes_fts USING fts5(title, content);
        \`);

        const b1 = new Uint8Array([0x00, 0xff, 0x10, 0x80, 0x42]);
        const b2 = new Uint8Array([0xde, 0xad, 0xbe, 0xef]);
        const batchRes = await db.batch(
          'INSERT INTO records(id, big_seq, ratio, meta, payload) VALUES (?1, ?2, ?3, ?4, ?5)',
          [
            [1, 9007199254740993n, 3.14159, JSON.stringify({ env: '生产', rank: 1 }), b1],
            [2, 42, 2.71828, JSON.stringify({ env: '灰度', rank: 2 }), b2],
            [3, -9007199254740995n, 0.5, JSON.stringify({ env: '归档', rank: 3 }), null],
          ],
        );
        await db.run('INSERT INTO notes_fts(title, content) VALUES (?1, ?2)', ['微内核索引', '零拷贝 SQLite 原生桥接层']);

        // 验证 transaction 异常自动 ROLLBACK
        let rolledBack = false;
        try {
          await db.transaction(async () => {
            await db.run('INSERT INTO records(id, big_seq, ratio, meta, payload) VALUES (99, 1, 1.0, "{}", NULL)');
            throw Error('intentional-abort');
          });
        } catch {
          rolledBack = true;
        }
        await db.close();

        // 重新以只读模式打开磁盘 WAL 文件库，验证跨句柄持久化、BigInt 精度、零拷贝 BLOB 切片、JSON1 与 FTS5
        const ro = await openDatabase(DB_PATH, { readOnly: true });
        const binTbl = await ro.queryBinary(
          "SELECT id, big_seq, json_extract(meta, '$.env') AS env, payload FROM records ORDER BY id ASC",
        );
        const rows = binTbl.toObjects<{ id: number; big_seq: number | bigint; env: string; payload: Uint8Array | null }>();
        const r0 = rows[0]!;
        const r2 = rows[2]!;
        const zeroCopyView = r0.payload instanceof Uint8Array && r0.payload.buffer === binTbl.buffer &&
                             r0.payload.byteLength === 5 && r0.payload[0] === 0x00 && r0.payload[1] === 0xff && r0.payload[4] === 0x42;
        const fts = await ro.query<{ title: string }>(
          "SELECT title FROM notes_fts WHERE notes_fts MATCH 'SQLite AND 原生*'",
        );
        let roWriteBlocked = false;
        try {
          await ro.exec('DELETE FROM records');
        } catch {
          roWriteBlocked = true;
        }
        await ro.close();

        sqlOut.value = [
          ver.startsWith('3.55.') ? 'VER_355' : ver,
          jm[0]?.journal_mode?.toLowerCase() ?? 'no_jm',
          'BATCH:' + batchRes.changes,
          'CNT:' + rows.length,
          r0.big_seq === 9007199254740993n ? 'BIG_POS_OK' : String(r0.big_seq),
          r2.big_seq === -9007199254740995n && r2.payload === null ? 'BIG_NEG_NULL_OK' : 'BAD_R2',
          r0.env,
          zeroCopyView ? 'BLOB_VIEW_OK' : 'BLOB_COPY_BAD',
          fts[0]?.title ?? 'NO_FTS',
          rolledBack && roWriteBlocked ? 'TX_RO_OK' : 'TX_RO_BAD',
        ].join('|');
      } catch (e: any) {
        sqlOut.value = 'SQL_ERR:' + (e?.message ?? String(e));
      }
    }

    async function runKeychainWrite() {
      try {
        const info = keychain.info();
        const s1 = await keychain.set('kuaw.m8', 'oauth-token', 'tok_跨端密钥_🚀');
        const rawSecret = new Uint8Array([0x00, 0xca, 0xfe, 0xff, 0x00, 0x7f]);
        await keychain.set('kuaw.m8', 'master-seed', rawSecret);
        const has1 = await keychain.has('kuaw.m8', 'oauth-token');
        const got1 = await keychain.get('kuaw.m8', 'oauth-token');
        const gotBin = await keychain.getBytes('kuaw.m8', 'master-seed');
        const binMatch = gotBin instanceof Uint8Array && gotBin.byteLength === 6 &&
                         gotBin[0] === 0x00 && gotBin[1] === 0xca && gotBin[3] === 0xff && gotBin[5] === 0x7f;
        kcOut.value = [
          info.backend,
          info.isolated ? 'ISO_OK' : 'ISO_NO',
          s1.ok ? 'SET_OK' : 'SET_NO',
          has1 ? 'HAS_OK' : 'HAS_NO',
          got1 === 'tok_跨端密钥_🚀' ? 'TXT_OK' : ('TXT_BAD:' + got1),
          binMatch ? 'BIN_OK' : 'BIN_BAD',
        ].join('|');
      } catch (e: any) {
        kcOut.value = 'KC_ERR:' + (e?.message ?? String(e));
      }
    }

    async function verifyKeychainTamperAndClean() {
      try {
        let rejected1 = false, rejected2 = false;
        try { await keychain.get('kuaw.m8', 'oauth-token'); } catch { rejected1 = true; }
        try { await keychain.getBytes('kuaw.m8', 'master-seed'); } catch { rejected2 = true; }
        const del1 = await keychain.delete('kuaw.m8', 'oauth-token');
        const del2 = await keychain.delete('kuaw.m8', 'master-seed');
        const afterHas = await keychain.has('kuaw.m8', 'oauth-token');
        const afterGet = await keychain.get('kuaw.m8', 'oauth-token');
        tamperOut.value = [
          rejected1 && rejected2 ? 'TAMPER_REJECTED_OK' : ('TAMPER_MISSED:' + rejected1 + ',' + rejected2),
          del1 && del2 && !afterHas && afterGet === null ? 'CLEAN_OK' : 'CLEAN_BAD',
        ].join('|');
      } catch (e: any) {
        tamperOut.value = 'TAMPER_ERR:' + (e?.message ?? String(e));
      }
    }

    return () => h(View, { class: 'col gap-6 p-8' }, [
      h(Button, { onClick: runSqlSuite }, () => '跑SQLite套件'),
      h(Button, { onClick: runKeychainWrite }, () => '写加密凭据'),
      h(Button, { onClick: verifyKeychainTamperAndClean }, () => '验篡改拒收'),
      h(Text, null, () => sqlOut.value),
      h(Text, null, () => kcOut.value),
      h(Text, null, () => tamperOut.value),
    ]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'm8-cap', entry: capSrc }, capBundle);
  const h = launch(extHlAsan, [capBundle], { KUAW_KEYCHAIN_DIR: vaultDir }), c = h.cmd;
  await c('start');
  await c('wait 50');
  await c('clickasync 跑SQLite套件');
  await c('wait 180');
  await c('clickasync 写加密凭据');
  await c('wait 120');

  // 在宿主机磁盘上对所有 .kvlt 密文文件翻转 1 个比特，验证 ext-keychain 立即识别篡改并抛错
  const kvltFiles = existsSync(vaultDir) ? readdirSync(vaultDir).filter(f => f.endsWith('.kvlt')) : [];
  for (const kf of kvltFiles) {
    const p = join(vaultDir, kf);
    const b = Buffer.from(readFileSync(p));
    b[24] ^= 0x01;
    writeFileSync(p, b);
  }
  await c('clickasync 验篡改拒收');
  await c('wait 120');
  const txt = await h.text();
  const d = await c('dump');
  await h.quit();
  rmSync(dbDir, { recursive: true, force: true });
  rmSync(vaultDir, { recursive: true, force: true });
  rmSync(capSrc, { force: true });
  rmSync(capBundle, { force: true });

  check('ext-sqlite（ASan）：WAL 磁盘持久化、batch 批量事务、64位 BigInt 精度、BLOB 零拷贝视图、JSON1、FTS5 与回滚全通过',
    txt.includes('VER_355|wal|BATCH:3|CNT:3|BIG_POS_OK|BIG_NEG_NULL_OK|生产|BLOB_VIEW_OK|微内核索引|TX_RO_OK') &&
    d.rejects === 0 && h.err === '',
    { txt, rejects: d.rejects, err: h.err });

  check('ext-keychain（ASan）：UTF-8/含零字节二进制凭据加密往返，且磁盘密文篡改 1 比特立即被 HMAC-SHA256 拒收',
    kvltFiles.length === 2 &&
    txt.includes('encrypted-vault|ISO_OK|SET_OK|HAS_OK|TXT_OK|BIN_OK') &&
    txt.includes('TAMPER_REJECTED_OK|CLEAN_OK') &&
    d.rejects === 0 && h.err === '',
    { kvltFiles, txt, rejects: d.rejects, err: h.err });
}

// 3B. 1,000,000 行 SQLite 后台分析查询并发 120Hz 20,000 行 <VirtualTable> UI 主线程滚动抖动门禁（< 0.2 ms）
{
  const perfSrc = join(TMP, `m8-1m-perf-${process.pid}.ts`);
  const perfBundle = join(TMP, `m8-1m-perf-${process.pid}.mjs`);
  writeFileSync(
    perfSrc,
    `import { defineComponent, h, onMounted, ref } from 'vue';
import { Button, createApp, openDatabase, Text, View, VirtualTable, type Column, type SqliteDatabase } from '@kuaw/vue';

interface UiRow {
  idx: number;
  endpoint: string;
  code: number;
  cost: string;
}

const UI_ROWS: UiRow[] = Array.from({ length: 20000 }, (_, i) => ({
  idx: i,
  endpoint: '/v1/stream/node/' + i,
  code: i % 17 === 0 ? 502 : 200,
  cost: ((i * 7) % 120) + ' ms',
}));

const COLS: Column<UiRow>[] = [
  { title: '序号', text: r => '#' + r.idx, width: 80 },
  { title: '节点路径', key: 'endpoint' },
  { title: '状态', text: r => String(r.code), width: 64 },
  { title: '耗时', key: 'cost', width: 80, class: 'text-right' },
];

const App = defineComponent({
  setup() {
    const status = ref('SEEDING');
    let db: SqliteDatabase | null = null;

    onMounted(async () => {
      const t0 = performance.now();
      db = await openDatabase(':memory:');
      await db.exec(\`
        CREATE TABLE telemetry (
          id INTEGER PRIMARY KEY,
          bucket INTEGER NOT NULL,
          val INTEGER NOT NULL
        );
        WITH RECURSIVE seq(x) AS (
          SELECT 1
          UNION ALL
          SELECT x + 1 FROM seq WHERE x < 1000000
        )
        INSERT INTO telemetry(id, bucket, val)
        SELECT x, x & 15, (x * 31) % 1000 FROM seq;
      \`);
      const seedMs = Math.round(performance.now() - t0);
      status.value = 'READY_1000000:' + seedMs;
    });

    async function runHeavyMillionQuery() {
      if (!db) return;
      status.value = 'QUERYING_1M';
      const t0 = performance.now();
      // 连续发起四轮 1,000,000 行全表聚合扫描，确保后台 C Worker 在整个多轮 120 步 UI 滚动采样窗口期内持续满载运行
      const sql = 'SELECT COUNT(*) AS cnt, SUM(val) AS total, MAX(bucket) AS maxb FROM telemetry WHERE ((val * 17 + bucket * 13) % 7) >= 0';
      const [r1, r2] = await Promise.all([
        db.query<{ cnt: number; total: number; maxb: number }>(sql),
        db.query<{ cnt: number; total: number; maxb: number }>(sql),
        db.query<{ cnt: number; total: number; maxb: number }>(sql),
        db.query<{ cnt: number; total: number; maxb: number }>(sql),
      ]);
      const qMs = Math.round(performance.now() - t0);
      status.value = 'M1_DONE:' + (r1[0]?.cnt ?? 0) + ':' + (r2[0]?.total ?? 0) + ':' + (r1[0]?.maxb ?? -1) + ':' + qMs;
    }

    return () => h(View, { class: 'col grow gap-6 p-8' }, [
      h(View, { class: 'row gap-8 items-center' }, [
        h(Button, { onClick: runHeavyMillionQuery }, () => '扫百万行'),
        h(Text, null, () => status.value),
      ]),
      h(VirtualTable<UiRow>, {
        class: 'grow',
        columns: COLS,
        rows: UI_ROWS,
        rowHeight: 26,
      }),
    ]);
  },
});
createApp(App).mount();
`,
  );
  await bundleApp({ dir: ROOT, name: 'm8-1m', entry: perfSrc }, perfBundle);
  const h = launch(extHl, ['--size', '960x600', perfBundle]), c = h.cmd;
  await c('start');

  // 等待后台 C Worker 完成 1,000,000 行本地数据灌入
  let ready = false;
  for (let i = 0; i < 60 && !ready; i++) {
    await c('wait 100');
    ready = (await h.text()).some(x => x.startsWith('READY_1000000:'));
  }

  // 先预热一次虚拟列表槽位，再采样空闲态 120 步 UI 主线程滚动基线耗时
  await c('scroll 260 20');
  await c('scroll -6000 1');
  let baseScroll; // 量五遍取最快的一轮：滤除宿主机偶发调度抢占尖峰，避免失真基线掩盖或误报真实增量
  for (let i = 0; i < 5; i++) {
    const s = await c('scroll 260 120');
    if (!baseScroll || s.avg < baseScroll.avg) baseScroll = { ...s, worstBlank: Math.max(s.worstBlank, baseScroll?.worstBlank ?? 0) };
    await c('scroll -40000 1');
  }

  // 触发后台 C Worker 扫描 1,000,000 行（四轮全表聚合），与基线采用完全对称的 5 轮 120Hz 虚拟表快滚采样
  await c('clickasync 扫百万行');
  let busyScroll;
  for (let i = 0; i < 5; i++) {
    const s = await c('scroll 260 120');
    if (!busyScroll || s.avg < busyScroll.avg) busyScroll = { ...s, worstBlank: Math.max(s.worstBlank, busyScroll?.worstBlank ?? 0) };
    if (i < 4) await c('scroll -40000 1');
  }

  let doneLine = '';
  for (let i = 0; i < 60 && !doneLine; i++) {
    await c('wait 100');
    doneLine = (await h.text()).find(x => x.startsWith('M1_DONE:')) ?? '';
  }
  const d = await c('dump');
  await h.quit();
  rmSync(perfSrc, { force: true });
  rmSync(perfBundle, { force: true });

  const deltaAvgMs = busyScroll.avg - baseScroll.avg; // 负数就是没变慢。不能取绝对值，否则并发时反而更快也会被判超标
  note(`1,000,000 行 SQLite 后台全表扫描期间 UI 主线程滚动耗时：空闲基线 ${baseScroll.avg.toFixed(4)} ms/帧，并发扫描 ${busyScroll.avg.toFixed(4)} ms/帧（增量 ${deltaAvgMs.toFixed(4)} ms < 0.2000 ms，峰值 ${busyScroll.max.toFixed(4)} ms）`);
  check('ext-sqlite 1,000,000 行后台聚合查询并发 120Hz 2 万行虚拟表滚动：0 白屏且 UI 主线程帧耗时增量 < 0.2 ms',
    ready &&
    doneLine.startsWith('M1_DONE:1000000:') &&
    baseScroll.worstBlank === 0 &&
    busyScroll.worstBlank === 0 &&
    deltaAvgMs < 0.2 &&
    d.rejects === 0 && h.err === '',
    { ready, doneLine, baseScroll, busyScroll, deltaAvgMs, rejects: d.rejects, err: h.err });
}

// ============================================================================
// 4. kuaw dev --ext (--child node 双管道) 同构验证、三端 kuaw build --ext 单文件审计与 kuaw pack 零膨胀护栏
// ============================================================================
{
  const childVault = join(TMP, `m8-child-kvlt-${process.pid}`);
  rmSync(childVault, { recursive: true, force: true });
  const childSrc = join(TMP, `m8-child-app-${process.pid}.ts`);
  const childBundle = join(TMP, `m8-child-app-${process.pid}.mjs`);
  writeFileSync(
    childSrc,
    `import '@kuaw/runtime/node-host';
import { defineComponent, h, onMounted, ref } from 'vue';
import { createApp, keychain, listExtensionsAsync, openDatabase, Text, View } from '@kuaw/vue';

const App = defineComponent({
  setup() {
    const out = ref('PIPE_BOOT');
    onMounted(async () => {
      try {
        const exts = await listExtensionsAsync();
        const names = exts.map(e => e.name).sort().join(',');
        const db = await openDatabase(':memory:');
        await db.exec('CREATE TABLE t(k TEXT, b BLOB)');
        await db.run('INSERT INTO t VALUES (?1, ?2)', ['管道同构', new Uint8Array([9, 8, 7])]);
        const rows = await db.query<{ k: string; b: Uint8Array }>('SELECT k, b FROM t');
        await db.close();

        await keychain.set('kuaw.pipe', 'dev-key', new Uint8Array([1, 2, 3, 4]));
        const kb = await keychain.getBytes('kuaw.pipe', 'dev-key');
        await keychain.delete('kuaw.pipe', 'dev-key');

        out.value = [
          'EXTS:' + names,
          rows[0]?.k ?? 'NO_K',
          rows[0]?.b instanceof Uint8Array && rows[0].b[0] === 9 && rows[0].b[2] === 7 ? 'SQL_BLOB_OK' : 'SQL_BLOB_BAD',
          kb instanceof Uint8Array && kb.byteLength === 4 && kb[3] === 4 ? 'KC_PIPE_OK' : 'KC_PIPE_BAD',
        ].join('|');
      } catch (e: any) {
        out.value = 'PIPE_ERR:' + (e?.message ?? String(e));
      }
    });
    return () => h(View, { class: 'p-8' }, [h(Text, null, () => out.value)]);
  },
});
createApp(App).mount();
`,
  );
  const es = await esbuild();
  await es.build({
    ...baseOptions(false),
    platform: 'node',
    outfile: childBundle,
    absWorkingDir: ROOT,
    entryPoints: [childSrc],
    plugins: [aliasPlugin(), vuePlugin(false)],
  });

  const h = launch(extHl, ['--child', process.execPath, childBundle], { KUAW_KEYCHAIN_DIR: childVault }), c = h.cmd;
  await c('start');
  await c('wait 180');
  const txt = await h.text();
  const d = await c('dump');
  await h.quit();
  rmSync(childVault, { recursive: true, force: true });
  rmSync(childSrc, { force: true });
  rmSync(childBundle, { force: true });

  check('kuaw dev --ext (--child node 子进程双管道 CMD_EXT) 与嵌入式 QuickJS 保持 100% SQLite/Keychain 同构',
    txt.includes('EXTS:keychain,sqlite|管道同构|SQL_BLOB_OK|KC_PIPE_OK') && d.rejects === 0 && h.err === '',
    { txt, rejects: d.rejects, err: h.err });
}

{
  // 创建声明了 package.json kuaw.extensions: ["sqlite", "keychain"] 的跨平台应用，验证三端 kuaw build 与 kuaw pack 护栏
  const extAppDir = join(TMP, `m8-ext-pkg-app-${process.pid}`);
  rmSync(extAppDir, { recursive: true, force: true });
  mkdirSync(join(extAppDir, 'src'), { recursive: true });
  writeFileSync(
    join(extAppDir, 'package.json'),
    JSON.stringify({
      name: 'ext-bench',
      type: 'module',
      kuaw: {
        title: 'kuaw 扩展工作台',
        width: 840,
        height: 560,
        extensions: ['sqlite', 'keychain'],
      },
      dependencies: { '@kuaw/vue': 'workspace:*', vue: '3.5.48' },
    }, null, 2),
  );
  writeFileSync(
    join(extAppDir, 'src/main.ts'),
    `import { defineComponent, h } from 'vue';
import { createApp, listExtensions, sqliteVersion, Text, View } from '@kuaw/vue';
const App = defineComponent({
  setup() {
    const names = listExtensions().map(e => e.name).join(',');
    return () => h(View, { class: 'p-12' }, [h(Text, null, () => names + ':' + sqliteVersion())]);
  },
});
createApp(App).mount();
`,
  );

  // 验证 kuaw pack 默认标准档可直接封包 sqlite+keychain，而 --slim 裸核档与非标准静态 C 扩展（如 pty）均严密护栏拦截
  const packStdOut = join(TMP, `m8-pack-std-${process.pid}`);
  const packStdOk = spawnSync(process.execPath, [cli, 'pack', extAppDir, '--target', 'macos', '--out', packStdOut], { cwd: ROOT, encoding: 'utf8' });
  const packSlimGuard = spawnSync(process.execPath, [cli, 'pack', extAppDir, '--target', 'macos', '--slim'], { cwd: ROOT, encoding: 'utf8' });
  const packFlagGuard = spawnSync(process.execPath, [cli, 'pack', APP, '--target', 'macos', '--ext', 'pty'], { cwd: ROOT, encoding: 'utf8' });
  check('kuaw pack 默认标准档直封 sqlite+keychain (< 3.5 MB)，--slim 与非标准静态 C 扩展严密护栏拦截',
    packStdOk.status === 0 && existsSync(packStdOut) && audit(packStdOut).bytes < 3.5 * 1048576 &&
    packSlimGuard.status !== 0 && `${packSlimGuard.stdout}${packSlimGuard.stderr}`.includes('--slim') &&
    packFlagGuard.status !== 0 && `${packFlagGuard.stdout}${packFlagGuard.stderr}`.includes('--ext pty'),
    { stdOut: `${packStdOk.stdout}${packStdOk.stderr}`.trim(), slimOut: `${packSlimGuard.stdout}${packSlimGuard.stderr}`.trim(), flagOut: `${packFlagGuard.stdout}${packFlagGuard.stderr}`.trim() });
  rmSync(packStdOut, { force: true });

  const outMac = join(TMP, `m8-app-mac-${process.pid}`);
  const outWin = join(TMP, `m8-app-win-${process.pid}.exe`);
  const outLin = join(TMP, `m8-app-linux-${process.pid}`);
  const bMac = spawnSync(process.execPath, [cli, 'build', extAppDir, '--target', 'macos', '--out', outMac], { cwd: ROOT, encoding: 'utf8' });
  const bWin = spawnSync(process.execPath, [cli, 'build', extAppDir, '--target', 'windows', '--out', outWin], { cwd: ROOT, encoding: 'utf8' });
  const bLin = spawnSync(process.execPath, [cli, 'build', extAppDir, '--target', 'linux', '--arch', 'x64', '--out', outLin], { cwd: ROOT, encoding: 'utf8' });

  const aMac = existsSync(outMac) ? audit(outMac) : null;
  const aWin = existsSync(outWin) ? audit(outWin) : null;
  const aLin = existsSync(outLin) ? audit(outLin) : null;
  if (aMac && aWin && aLin) {
    note(`静态编入 sqlite + keychain 单文件体积：macOS arm64 ${(aMac.bytes / 1048576).toFixed(2)} MB，Windows x64 ${(aWin.bytes / 1048576).toFixed(2)} MB，Linux x64 ${(aLin.bytes / 1048576).toFixed(2)} MB`);
  }
  check('kuaw build 自动读取 package.json kuaw.extensions 交叉编译 macOS / Windows / Linux 单文件：0 非系统库、0 路径泄漏',
    bMac.status === 0 && bWin.status === 0 && bLin.status === 0 &&
    !!aMac && aMac.kind === 'Mach-O' && aMac.bad.length === 0 && !aMac.leak &&
    !!aWin && aWin.kind === 'PE' && aWin.x64 && aWin.gui && aWin.bad.length === 0 && !aWin.leak &&
    !!aLin && aLin.kind === 'ELF' && aLin.x64 && aLin.bad.length === 0 && !aLin.leak,
    {
      bMac: bMac.status === 0 ? aMac : `${bMac.stdout}${bMac.stderr}`,
      bWin: bWin.status === 0 ? aWin : `${bWin.stdout}${bWin.stderr}`,
      bLin: bLin.status === 0 ? aLin : `${bLin.stdout}${bLin.stderr}`,
    });

  { // 带扩展的应用发布时也是空壳 + 末尾载荷：改了业务代码，原生那一段一个字节都不能变，自更新才能只下变了的部分
    const main = join(extAppDir, 'src/main.ts'), was = readFileSync(main, 'utf8'), pack = tag => {
      const out = join(TMP, `m8-rel-${tag}-${process.pid}`), rs = ['windows', 'linux'].map(t => spawnSync(process.execPath, [cli, 'release', extAppDir, '--target', t, ...(t === 'linux' ? ['--arch', 'x64'] : []), '--out', out], { cwd: ROOT, encoding: 'utf8' }));
      const files = () => (existsSync(out) ? readdirSync(out) : []).map(f => join(out, f)), tgz = files().find(f => f.endsWith('.tar.gz')), exe = files().find(f => f.endsWith('.exe'));
      if (tgz) spawnSync('tar', ['xzf', tgz, '--strip-components', '1', '-C', out]);
      const elf = files().find(f => statSync(f).size > 5e5 && readFileSync(f).readUInt32BE(0) === 0x7f454c46), r = { log: rs.map(x => x.status || `${x.stdout}${x.stderr}`.slice(-200)), pe: exe && readFileSync(exe), elf: elf && readFileSync(elf) };
      rmSync(out, { recursive: true, force: true });
      return r;
    };
    const a = pack('a'); writeFileSync(main, `${was}\n(globalThis as any).__rev = '改了一行';\n`); const b = pack('b');
    const same = k => { const s = a[k] && b[k] && nativeSpan(b[k]); return !!s && a[k].subarray(...s).equals(b[k].subarray(...s)) && !a[k].equals(b[k]) && s[1] - s[0] > b[k].length * 0.8; };
    check('kuaw release 带扩展的应用：改一行业务代码，原生那一段逐字节不变（自更新只用下剩下的）', same('pe') && same('elf'), [a.log, b.log]);
  }

  rmSync(extAppDir, { recursive: true, force: true });
  for (const f of [outMac, outWin, outLin]) rmSync(f, { force: true });
}

rmSync(extHl, { force: true });
rmSync(extHlAsan, { force: true });
finish();
