// WebSocket 被测应用：把各种情况同时跑一遍，每种的经过写进一个 JSON 文件，由外面核对。
// 外面要先设好 globalThis.__ws = { base: 'ws://127.0.0.1:端口', out: 结果文件, tls?: 'wss://…', bad: [坏帧的路径], idle?: 要不要测 65 秒没消息, system?: 是不是系统自带的实现 }
import { h, ref } from 'vue';
import { createApp, fs, Text } from '@kuaw/vue';
const { base, out, tls, bad, idle, system } = (globalThis as any).__ws as { base: string; out: string; tls?: string; bad: string[]; idle?: boolean; system?: boolean };
type Step = string | [string, ...unknown[]];
const res: Record<string, Step[]> = {}, wait = (ms: number) => new Promise(r => setTimeout(r, ms));
const show = (d: unknown) => (typeof d === 'string' ? d : `[${new Uint8Array(d as ArrayBuffer)}]`);

/** 开一条连接，记下全过程，直到关闭。act 每收到一个事件调一次 */
function talk(name: string, url: string, act: (w: WebSocket, type: string, data?: any) => void = () => {}, arg?: any) {
  const log: Step[] = (res[name] = []), t0 = Date.now();
  return new Promise<void>(done => {
    const w = arg === undefined ? new WebSocket(url) : new WebSocket(url, arg);
    w.binaryType = 'arraybuffer';
    w.onopen = () => { log.push(['open', w.protocol]); act(w, 'open'); };
    w.onmessage = e => { log.push(['msg', show(e.data).slice(0, 80)]); act(w, 'msg', e.data); };
    w.onerror = e => { log.push(['error', (e as any).message]); };
    w.onclose = e => { log.push(['close', e.code, e.reason, e.wasClean, w.readyState, Date.now() - t0]); done(); };
    act(w, 'new');
  });
}
/** 只在打开时说一句，之后收到什么都关 */
const once = (say: string) => (w: WebSocket, t: string) => { if (t === 'open') w.send(say); else if (t === 'msg') w.close(1000); };
const err = (fn: () => unknown) => { try { fn(); return '没报错'; } catch (e) { return (e as Error).name; } };
const same = (a: any, b: any) => (typeof a === 'string' ? a === b : new Uint8Array(a).every((x, i) => x === new Uint8Array(b)[i]) && a.byteLength === b.byteLength);

/** 正常的连接和请求旁边，混着一批连到一半就反悔的、被服务端拒绝的，来 5 轮：正常的一条都不能受牵连 */
async function churn() {
  let ok = 0, quit = 0, left = 0;
  const odd: Step[] = [], http = base.replace('ws', 'http');
  const get = async (n: string, cut: number) => { // cut：多少毫秒后取消，-1 = 不取消
    const c = new AbortController();
    if (cut >= 0) setTimeout(() => c.abort(), cut);
    try { const t = await (await fetch(`${http}/slow?${n}`, { signal: c.signal })).text(); return t === `${n}\n`.repeat(8) ? '全' : `收到的不对：${t.slice(0, 60)}`; } catch (e) { return cut >= 0 ? '取消了' : `失败：${(e as Error).message}`; }
  };
  for (let r = 0; r < 5; r++) await Promise.all(Array.from({ length: 40 }, async (_, i) => {
    await wait(i * 2);
    const w = `w${r}-${i}`, q = `q${r}-${i}`, f = `f${r}-${i}`, x = `x${r}-${i}`, cut = i * 7 % 60;
    const [, , , bye, got, gave] = await Promise.all([
      talk(w, `${base}/many?${w}`, (s, t, d) => { if (t === 'open') s.send(w); if (t === 'msg' && d === w) s.close(1000); }),
      talk(q, `${base}/silent`, (s, t) => { if (t === 'new') setTimeout(() => s.close(), cut); }),
      talk(x, `${base}/busy`),
      (async () => { for (let k = 0; k < 4; k++) try { const t = await (await fetch(`${http}/bye?${x}`, k % 2 ? { method: 'POST', body: x } : {})).text(); if (t !== 'ok') return t; } catch (e) { return `第 ${k} 次：${(e as Error).message}`; } })(),
      i % 2 ? get(f, -1) : '全', i % 2 ? get(`c${r}-${i}`, cut) : '取消了',
    ]);
    const l = res[w]!, e = res[q]!.at(-1) as any[];
    if (l.length === 3 && (l[2] as any)[1] === 1000 && got === '全') ok++; else odd.push([w, l, got] as never);
    if (e[1] === 1006 && e[5] < 2000 && (gave === '取消了' || gave === '全')) quit++; else odd.push([q, res[q], gave] as never);
    if (bye) odd.push([`fetch ${x}`, bye] as never); else left++;
    if (!res[x]!.some(s => s[0] === 'error')) odd.push([x, res[x]] as never);
    delete res[w]; delete res[q]; delete res[x];
  }));
  res.churn = [['ok', ok, quit, left], ...odd];
}

const jobs: Record<string, () => Promise<unknown>> = {
  // 各种长度的边界：125 / 126 / 65535 / 65536 换用不同的长度写法，3 MB 要分很多次才发得完
  async echo() {
    const big = '长消息🌊'.repeat(180000), bytes = (n: number) => Uint8Array.from({ length: n }, (_, i) => i * 7 & 255).buffer;
    const all: any[] = ['', '你好 🌊\u0000 end', 'a'.repeat(125), 'b'.repeat(126), 'c'.repeat(65535), 'd'.repeat(65536), big, bytes(0), bytes(3), bytes(126), bytes(65536), bytes(3000000)], bad: number[] = [];
    let at = 0;
    await talk('echo', `${base}/echo`, (w, t, d) => {
      if (t === 'open') for (const m of all) w.send(m);
      if (t !== 'msg') return;
      if (!same(all[at]!, d)) bad.push(at);
      if (++at === all.length) w.close(3001, '测完了');
    });
    res.echo = [res.echo!.at(-1)!, ['got', at, bad]];
  },
  proto: () => talk('proto', `${base}/proto`, (w, t) => { if (t === 'open') w.close(); }, { protocols: ['v1', 'v2'], headers: { Authorization: 'Bearer t', Host: 'evil', 'X-Two': 'a\r\nX-Inject: 1' } }),
  glued: () => talk('glued', `${base}/glued`, (w, t) => { if (t === 'msg') w.close(1000); }),
  multi: () => talk('multi', `${base}/multi`, once('嗨')),
  drip: () => talk('drip', `${base}/drip`, (w, t) => { if (t === 'msg') w.close(1000); }),
  pong: () => talk('pong', `${base}/pong`, once('!ping')),
  bye: () => talk('bye', `${base}/bye`, once('!bye')),
  bare: () => talk('bare', `${base}/bare`, once('!bare')),
  drop: () => talk('drop', `${base}/drop`, once('!drop')),
  half: () => talk('half', `${base}/half`, once('坏\ud83c')),
  deaf: () => talk('deaf', `${base}/deaf`, (w, t) => { if (t === 'open') w.close(1000); }),
  quit: () => talk('quit', `${base}/silent`, (w, t) => { if (t === 'new') setTimeout(() => w.close(), 80); }),
  nobody: () => talk('nobody', 'ws://127.0.0.1:9'),
  nohost: () => talk('nohost', 'ws://nobody.invalid/'),
  async order() { // 收的时候业务卡住 300 毫秒：一条不少，顺序不乱
    let n = 0, wrong = 0;
    await talk('order', `${base}/order`, (w, t, d) => {
      if (t === 'open') { w.send('!flood 5000'); for (const end = Date.now() + 300; Date.now() < end;); }
      if (t === 'msg') { if (d !== `第 ${n++} 条`) wrong++; if (n === 5000) w.close(1000); }
    });
    res.order = [['got', n, wrong], res.order!.at(-1)!];
  },
  async many() { // 40 条同时开，来 5 轮。偶尔才坏一条的问题，要留下那一条的全过程
    let ok = 0;
    const odd: Step[] = [];
    for (let round = 0; round < 5; round++) {
      const names = Array.from({ length: 40 }, (_, i) => `many${round}-${i}`);
      await Promise.all(names.map(n => talk(n, `${base}/many?${n}`, (w, t, d) => { if (t === 'open') w.send(n); if (t === 'msg' && d === n) w.close(1000); })));
      for (const n of names) {
        const l = res[n]!;
        if (l.length === 3 && (l[2] as any)[1] === 1000) ok++; else odd.push([n, l] as never);
        delete res[n];
      }
    }
    res.many = [['ok', ok], ...odd];
    await churn();
  },
  async buffered() {
    const seen: number[] = [];
    await talk('buffered', `${base}/sink`, (w, t) => {
      if (t !== 'open') return;
      w.send('中文'); w.send(new Uint8Array(8 << 20)); seen.push(w.bufferedAmount);
      const timer = setInterval(() => { if (!w.bufferedAmount) { clearInterval(timer); seen.push(0); w.close(1000); w.send('关了还发'); seen.push(w.bufferedAmount); } }, 10);
    });
    res.buffered!.push(['seen', ...seen]);
  },
  async rules() { // 参数不对时要当场报错，错误名和浏览器一致
    const w = new WebSocket(`${base}/rules`), log: Step[] = (res.rules = []), order: string[] = [];
    log.push(['bad url', err(() => new WebSocket('nope')), err(() => new WebSocket('ftp://a/')), err(() => new WebSocket('ws://a/#x')), err(() => new WebSocket('ws://a/', ['x', 'x'])), err(() => new WebSocket('ws://a/', 'a b'))]);
    log.push(['early send', err(() => w.send('x')), w.readyState, WebSocket.OPEN, w.url === `${base}/rules`]);
    log.push(['bad close', err(() => w.close(1001)), err(() => w.close(1000, '长'.repeat(42)))]);
    w.addEventListener('open', () => { throw Error('故意的，不该影响后面'); }, { once: true });
    w.addEventListener('open', { handleEvent() { order.push('对象'); } } as any);
    w.onopen = () => { order.push('属性'); w.close(1000, '好'); };
    const no = () => order.push('不该来'); w.addEventListener('close', no); w.removeEventListener('close', no);
    await new Promise<void>(r => w.addEventListener('close', () => r()));
    log.push(['order', order.join()]);
  },
};
for (const b of ['refuse', 'garbage', 'forged', 'odd', ...bad]) if (!(system && b === 'big')) jobs[b] = () => talk(b, `${base}/${b}`);
jobs.mute = () => talk('mute', `${base}/mute`, () => {}, 'v1');
if (system) jobs.huge = () => talk('huge', `${base}/huge`); // 不演 big（只发帧头，不发内容）：系统的实现不看帧头里报的长度，会一直等。所以真发 33 MB
else jobs.drip1 = () => talk('drip1', `${base}/drip1`, (w, t) => { if (t === 'msg') w.close(1000); });
jobs.fetch = async () => { res.fetch = [['status', (await fetch(`${base.replace('ws', 'http')}/fetch`, { headers: { 'X-First': 'a', Authorization: 'Bearer t', 'X-Last': 'z' } })).status], ['中文', await fetch(base.replace('ws', 'http'), { headers: { 'X-A': '一' } }).then(() => '发出去了', e => e.name), err(() => new WebSocket(base, { headers: { 'X-A': '一' } }))]]; };
if (tls) jobs.tls = () => talk('tls', `${tls}/echo`, once('加密的'));

if (idle) jobs.idle = () => talk('idle', `${base}/idle`, (w, t) => { if (t === 'msg') w.close(1000); }); // 系统自带的实现默认 30～60 秒没消息就断开

const state = ref('跑着');
createApp({ setup: () => () => h(Text, null, () => state.value) }).mount();
void (async () => {
  const left = new Set(Object.keys(jobs));
  await Promise.race([wait(idle ? 75000 : 15000), Promise.all(Object.entries(jobs).map(([k, fn]) => fn().catch(e => { res[k] = [['崩了', String(e)]]; }).then(() => left.delete(k))))]); // 有卡住的也要写出来，才知道卡在哪
  for (const k of left) (res[k] ??= []).push(['卡住了']);
  await wait(50);
  fs.writeText(`${out}.tmp`, JSON.stringify(res));
  fs.rename(`${out}.tmp`, out); // 外面一看到文件就读，不能让它读到写了一半的
  state.value = '跑完了';
})();
