// QuickJS-NG 事件循环基础前奏：console、定时器队列（kuaw.ontimer）、queueMicrotask 与高精度单调时钟 performance.now()。
type Timer = { id: number; at: number; fn: () => void };
const g = globalThis as any;

if (!g.console) {
  const safe = (x: unknown) => { try { return JSON.stringify(x) ?? String(x); } catch { return String(x); } };
  const p = (...a: any[]) => kuaw.log(a.map(x => (x && x.stack ? `${x}\n${x.stack}` : typeof x === 'object' ? safe(x) : String(x))).join(' '));
  g.console = { log: p, info: p, warn: p, error: p, debug: p };
}

if (!g.setTimeout) {
  let q: Timer[] = [], id = 0;
  const now = () => kuaw.now() / 1e6;
  g.setTimeout = (fn: (...a: any[]) => void, ms = 0, ...a: any[]) => { q.push({ id: ++id, at: now() + ms, fn: () => fn(...a) }); return id; };
  g.setInterval = (fn: (...a: any[]) => void, ms = 0, ...a: any[]) => {
    const me = ++id, go = () => { q.push({ id: me, at: now() + Math.max(1, ms), fn: () => { go(); fn(...a); } }); };
    go();
    return me;
  };
  g.clearTimeout = g.clearInterval = (i: number) => { q = q.filter(t => t.id !== i); };
  kuaw.ontimer = () => {
    const t = now(), due = q.filter(x => x.at <= t).sort((a, b) => a.at - b.at || a.id - b.id);
    for (const x of due) {
      if (!q.includes(x)) continue;
      q.splice(q.indexOf(x), 1);
      try { x.fn(); } catch (e) { console.error(e); }
    }
    // 刚执行过就返回 0，让宿主马上再问一次：await 后面的代码要等这个函数返回之后才跑，它新设的定时器现在还看不见。
    // 直接按队列算的话，`while (true) { await sleep(1000); … }` 跑一两轮就停住，直到用户动一下鼠标才继续
    if (due.length) return 0;
    return q.length ? Math.max(0, Math.min(...q.map(x => x.at)) - now()) : -1;
  };
}

g.queueMicrotask ??= (fn: () => void) => { Promise.resolve().then(fn); };

if (!g.performance) {
  const t0 = kuaw.now();
  g.performance = {
    timeOrigin: Date.now(),
    now: () => (kuaw.now() - t0) / 1e6,
  };
}

export {};
