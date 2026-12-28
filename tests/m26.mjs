// M26 WebSocket。服务端是手写的，会故意发坏帧、粘包、断线。同一份应用在几个宿主上各跑一遍。
import { existsSync, readFileSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { buildNative } from '../native/scripts/build-native.mjs';
import { makeCert, prepare } from './fixtures/ws/run.mjs';
import { verify } from './fixtures/ws/verify.mjs';
import { BUILD_DIR, check, finish, host, launch, TMP } from './lib.mjs';

const id = process.pid, hl = join(BUILD_DIR, 'bin', `m26-hl-${id}`), hlSan = join(BUILD_DIR, 'bin', `m26-hl-asan-${id}`);
const [mac] = await Promise.all([host('app'), buildNative({ kind: 'headless', out: hl }), buildNative({ kind: 'headless', sanitize: true, out: hlSan })]);
const cert = makeCert();
if (cert.why) { check('用 openssl 签测试证书', false, cert.why); finish(); }

async function suite(tag, bin, { env, each }) {
  const name = tag.replace(/\W/g, '') || 'plain', out = join(TMP, `m26-${id}-${name}-${env ? 'ca' : ''}.json`), p = await prepare(`${name}${env ? 'ca' : ''}`, { out, pem: cert.pem, system: bin === mac });
  const h = launch(bin, [p.js], env);
  await h.cmd('start');
  for (let i = 0; i < 1500 && !existsSync(out); i++) await h.cmd('wait 15'); // 无头宿主只在收到命令时才处理业务交来的东西，光等文件它不会动
  each(existsSync(out) ? JSON.parse(readFileSync(out, 'utf8')) : {}, p.log, h);
  await h.quit();
  p.close();
  rmSync(out, { force: true });
}
await Promise.all([
  suite('macOS 系统实现', mac, { each: (r, log, h) => { verify('macOS 系统实现', r, log, { strict: false }); check('macOS 系统实现：证书不可信也拒绝', r.tls?.at(-1)?.[1] === 1006 && !r.tls.some(x => x[0] === 'open'), r.tls); } }),
  suite('无头', hl, { env: { KUAW_TEST_CA: cert.crt }, each: (r, log) => verify('无头', r, log, { tls: true }) }),
  suite('无头（ASan + UBSan）', hlSan, {
    each: (r, log, h) => { // 这一遍不给证书：自己签的必须拒绝
      verify('无头（ASan + UBSan）', r, log);
      check('证书不可信：连不上，不会悄悄放行', r.tls?.at(-1)?.[1] === 1006 && !r.tls.some(x => x[0] === 'open') && /证书|cert|SSL/i.test(r.tls[0][1]), r.tls);
      check('没有内存错误', !/ERROR: AddressSanitizer|runtime error/.test(h.err), h.err);
    },
  }),
]);
finish();
