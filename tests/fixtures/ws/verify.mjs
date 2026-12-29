// 核对被测应用写出来的结果。各平台的出错文字不一样，只看有没有把原因说出来
import { BAD } from './server.mjs';
import { check } from '../../lib.mjs';
/** strict：帧由我们自己拆（Linux、无头）。系统自带的实现拆帧时，坏帧怎么回应由系统决定，只要求断开 */
export function verify(tag, r, log, { strict = true, tls = false, idle = false } = {}) {
  const end = k => r[k]?.at(-1) ?? [], has = (k, t) => r[k]?.some(x => x[0] === t), msgs = k => r[k]?.filter(x => x[0] === 'msg').map(x => x[1]);
  const clean = (k, code, why = '') => end(k)[0] === 'close' && end(k)[1] === code && end(k)[2] === why && end(k)[3] === true && end(k)[4] === 3 && !has(k, 'error');
  const broke = k => end(k)[0] === 'close' && end(k)[1] === 1006 && end(k)[3] === false && has(k, 'error');
  const see = ks => Object.fromEntries(ks.map(k => [k, r[k]]));
  check(`${tag}：12 条消息原样回来，从空的到 3 MB，文字和二进制都有；带原因正常关`, r.echo?.[1]?.[1] === 12 && !r.echo[1][2].length && r.echo[0][1] === 3001 && r.echo[0][3], r.echo);
  const hd = log.headers.proto ?? {};
  check(`${tag}：子协议取服务端选的那个；自己的请求头带过去了，握手用的头改不了，换行塞不进新的头`, r.proto?.[0]?.[1] === 'v2' && hd.authorization?.startsWith('Bearer') && hd.host !== 'evil' && !hd['x-inject'] && clean('proto', 1005), [r.proto, hd]);
  check(`${tag}：第一条消息和握手粘在一起、或者一个字节一个字节来，都收得到`, msgs('glued')?.[0] === '和握手粘在一个包里' && msgs('drip')?.[0] === '一个字节一个字节来 🌊' && (!strict || msgs('drip1')?.[0] === '一个字节一个字节来 🌊'), see(['glued', 'drip', 'drip1']));
  check(`${tag}：服务端回的 Connection 头带多个值（标准允许）${strict ? '也连得上' : '：连得上，或者说清楚是这个原因'}`, msgs('multi')?.[0] === '嗨' || (!strict && broke('multi') && r.multi[0][1].includes('Connection')), r.multi);
  check(`${tag}：分片的消息拼得回来，中间插的 ping 当场回`, msgs('pong')?.[0] === '分片了' && log.pongs.includes('在吗') && log.pongs.includes(''), [r.pong, log.pongs]);
  check(`${tag}：服务端先说再见：关闭码、原因都拿得到，并且回了礼`, clean('bye', 4001, '服务端：再见') && log.closes.bye?.[0]?.[0] === 4001 && clean('bare', 1005), [see(['bye', 'bare']), log.closes.bye]);
  check(`${tag}：对方突然断线：先报错再关，码是 1006`, broke('drop'), r.drop);
  check(`${tag}：半个表情符号换成 �，不会害得连接被断开`, msgs('half')?.[0] === '坏\ufffd' && clean('half', 1000), r.half);
  check(`${tag}：握手不对的都连不上，并说清楚原因`, ['refuse', 'garbage', 'forged', 'odd', 'mute', 'nobody', 'nohost'].every(k => broke(k) && !has(k, 'open') && r[k][0][1].length > 3) && r.refuse[0][1].includes('403'), see(['refuse', 'garbage', 'forged', 'odd', 'mute', 'nobody', 'nohost']));
  const bads = Object.keys(BAD);
  if (strict) check(`${tag}：${bads.length} 种坏帧都断开，关闭帧里带的码正确`, bads.every(k => broke(k) && !msgs(k).length && log.closes[k]?.[0]?.[0] === BAD[k][0]), [see(bads), log.closes]);
  else check(`${tag}：坏帧都断得开，不会当成正常消息；33 MB 的消息收到一半就断`, [...bads.filter(k => k !== 'big'), 'huge'].every(k => end(k)[0] === 'close' && !msgs(k).length), see([...bads, 'huge']));
  check(`${tag}：还没连上就 close()：马上结束，不等服务端`, broke('quit') && !has('quit', 'open') && end('quit')[5] < 2000, r.quit);
  check(`${tag}：我们说了要关、对方一直不应：等几秒就断`, end('deaf')[0] === 'close' && end('deaf')[5] < 15000, r.deaf);
  check(`${tag}：业务卡住 300 毫秒，5000 条消息一条不少、顺序不乱；40 条连接同时开、来 5 轮，互不串`, r.order?.[0]?.[1] === 5000 && r.order[0][2] === 0 && r.many?.[0]?.[1] === 200, [r.order, r.many, ...(r.many ?? []).slice(1).map(x => [x[0], log.trace[x[0]] ?? '服务端没见过这条'])]);
  check(`${tag}：旁边 200 条连接被拒绝、200 条连接和 100 个请求中途反悔、800 个请求回完就被关，正常的一个不受牵连，没有请求走到正要关的旧连接上`, String(r.churn?.[0]) === 'ok,200,200,200' && !log.stray.length, [r.churn, log.stray, ...(r.churn ?? []).slice(1).map(x => [x[0], log.trace[x[0]] ?? '服务端没见过这条'])]);
  check(`${tag}：bufferedAmount 发出去之前算得准，发完归零`, String(r.buffered?.at(-1)) === `seen,${6 + (8 << 20)},0,${'关了还发'.length * 3}`, r.buffered);
  if (idle) check(`${tag}：65 秒没有任何消息，连接还在`, msgs('idle')?.[0] === '还在' && clean('idle', 1000), r.idle);
  const fh = log.headers.fetch ?? {};
  check(`${tag}：fetch 的请求头一个不少；头里有中文就当场报 TypeError，和 Node、浏览器一样`, r.fetch?.[0]?.[1] === 403 && fh.authorization === 'Bearer t' && fh['x-first'] === 'a' && fh['x-last'] === 'z' && String(r.fetch[1]) === '中文,TypeError,TypeError', [r.fetch, fh]);
  const S = 'SyntaxError';
  check(`${tag}：参数不对当场报错，错误名和浏览器一致；一个监听出错不影响别的`, JSON.stringify(r.rules) === JSON.stringify([['bad url', S, S, S, S, S], ['early send', 'InvalidStateError', 0, 1, true], ['bad close', 'InvalidAccessError', S], ['order', '属性,对象']]), r.rules);
  if (tls) check(`${tag}：wss:// 加密连接能收发`, msgs('tls')?.[0] === '加密的' && clean('tls', 1000), r.tls);
}
