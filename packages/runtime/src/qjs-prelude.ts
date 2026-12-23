// QuickJS-NG 只有语言本身，没有 console 和定时器；这里补上。Node 里什么都不做。必须最先 import。
type Timer = { id: number; at: number; fn: () => void };
const g = globalThis as any;
if (!g.console) {
  const p = (...a: any[]) => kuaw.log(a.map(x => (x && x.stack ? `${x}\n${x.stack}` : typeof x === 'object' ? safe(x) : String(x))).join(' '));
  const safe = (x: unknown) => { try { return JSON.stringify(x) ?? String(x); } catch { return String(x); } };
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
  // js.c 每轮循环调一次：执行到期的，返回离下一个还有几毫秒
  kuaw.ontimer = () => {
    const t = now(), due = q.filter(x => x.at <= t).sort((a, b) => a.at - b.at || a.id - b.id);
    for (const x of due) {
      if (!q.includes(x)) continue; // 被前面的回调取消了
      q.splice(q.indexOf(x), 1);
      try { x.fn(); } catch (e) { console.error(e); }
    }
    return q.length ? Math.max(0, Math.min(...q.map(x => x.at)) - now()) : -1;
  };
}
g.queueMicrotask ??= (fn: () => void) => { Promise.resolve().then(fn); };
