// 跑在业务子进程里：连回 kuaw dev，收"换这个模块"的指令。宿主接口由 node --import 预先装好（见 dev-server.ts）。
import { catchErrors, clearError, showError, swap, teardown } from '@kuaw/vue/hmr';
import { connect } from 'node:net';
import { createInterface } from 'node:readline';
export type ToChild = { type: 'load'; url: string } | { type: 'swap'; file: string; url: string; templateOnly: boolean } | { type: 'error'; title: string; detail: string };
export type ToServer = { type: 'hello' } | { type: 'loaded'; ms: number } | { type: 'swapped'; file: string; ms: number } | { type: 'reload'; file: string };

const report = catchErrors(), sock = connect(process.env.KUAW_DEV_PIPE!), say = (m: ToServer) => sock.write(`${JSON.stringify(m)}\n`);
sock.on('error', () => process.exit(0)).on('close', () => process.exit(0));
let chain = Promise.resolve();
createInterface({ input: sock }).on('line', l => { chain = chain.then(() => handle(JSON.parse(l))).catch(report); }); // 一条一条来，连续存盘时不会交错
async function handle(m: ToChild): Promise<void> {
  const t = performance.now();
  if (m.type === 'error') return showError(m.title, m.detail);
  if (m.type === 'load') {
    teardown();
    clearError();
    await import(m.url);
    say({ type: 'loaded', ms: performance.now() - t });
    return;
  }
  const mod = await import(m.url);
  clearError();
  if (swap(m.file, mod, m.templateOnly)) say({ type: 'swapped', file: m.file, ms: performance.now() - t });
  else say({ type: 'reload', file: m.file });
}
say({ type: 'hello' });
