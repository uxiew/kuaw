// 起服务端、签证书、把被测应用打好包。m26、linux-desktop、windows-desktop 共用
import { spawnSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { bundleApp } from '../../../packages/cli/src/compiler.ts';
import { ROOT, TMP } from '../../lib.mjs';
import { BAD, serve } from './server.mjs';

/** 自己签一张证书。host 是客户端连的名字或地址 */
export function makeCert(names = ['IP:127.0.0.1']) {
  const base = join(TMP, `ws-${process.pid}`), crt = `${base}.crt`, key = `${base}.key`;
  const r = spawnSync('openssl', ['req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:prime256v1', '-nodes', '-days', '2', '-subj', '/CN=kuaw-test', '-addext', `subjectAltName=${names.join(',')}`, '-keyout', key, '-out', crt], { encoding: 'utf8' });
  return r.status ? { why: r.stderr || String(r.error) } : { crt, pem: { cert: readFileSync(crt), key: readFileSync(key) } };
}
/** host：应用从哪里看得到服务端；out：应用把结果写到哪（它自己眼里的路径）；bind：服务端听在哪 */
export async function prepare(name, { out, pem, host = '127.0.0.1', bind = '127.0.0.1', idle = false, system = false }) {
  const s = await serve(0, undefined, bind), t = pem ? await serve(0, pem, bind) : null, id = `ws-${process.pid}-${name}`, set = join(TMP, `${id}-set.ts`), src = join(TMP, `${id}.ts`);
  writeFileSync(set, `(globalThis as any).__ws = ${JSON.stringify({ base: `ws://${host}:${s.port}`, tls: t ? `wss://${host}:${t.port}` : undefined, out, idle, system, bad: Object.keys(BAD) })};`);
  writeFileSync(src, `import ${JSON.stringify(set)};\nimport ${JSON.stringify(join(ROOT, 'tests/fixtures/ws/app.ts'))};`);
  return { js: (await bundleApp({ dir: ROOT, entry: src, name: id }, join(TMP, `${id}.mjs`))).outfile, src, log: s.log, close: () => { s.close(); t?.close(); } };
}
