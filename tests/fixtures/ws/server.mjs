// 手写的 WebSocket 服务端：能故意发不守规矩的帧，现成的库做不到。/echo 正常回话，其余路径各演一种情况。
// 单独跑：node tests/fixtures/ws/server.mjs <端口> [证书 私钥]，打印“好了”之后就能连
import { createHash } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { createServer as createSecure } from 'node:https';

export function frame(op, body = '', { fin = true, rsv = 0, mask = false } = {}) {
  const b = Buffer.from(body), n = b.length, h = Buffer.alloc(n < 126 ? 2 : n < 65536 ? 4 : 10);
  h[0] = (fin ? 0x80 : 0) | rsv << 4 | op;
  h[1] = (mask ? 0x80 : 0) | (n < 126 ? n : n < 65536 ? 126 : 127);
  if (n >= 65536) h.writeBigUInt64BE(BigInt(n), 2); else if (n >= 126) h.writeUInt16BE(n, 2);
  return Buffer.concat([h, ...(mask ? [Buffer.alloc(4)] : []), b]);
}
const shut = (code, why = '') => { const b = Buffer.alloc(2 + Buffer.byteLength(why)); b.writeUInt16BE(code); b.write(why, 2); return b; };
// 坏帧：连上就发，客户端应当断开，并在自己的关闭帧里带上对应的码
export const BAD = {
  rsv: [1002, () => frame(1, 'x', { rsv: 4 })], op: [1002, () => frame(3, 'x')], masked: [1002, () => frame(1, 'x', { mask: true })],
  ping: [1002, () => frame(9, 'x'.repeat(126))], cont: [1002, () => frame(0, 'x')], nested: [1002, () => Buffer.concat([frame(1, 'a', { fin: false }), frame(1, 'b')])],
  utf8: [1007, () => frame(1, Buffer.from([0xe4, 0xbd]))], utf8s: [1007, () => Buffer.concat([frame(1, Buffer.from([0xe4]), { fin: false }), frame(0, 'A')])], close1: [1002, () => frame(8, Buffer.from([3]))], code: [1002, () => frame(8, shut(1005))],
  big: [1009, () => { const h = Buffer.alloc(10); h[0] = 0x82; h[1] = 127; h.writeBigUInt64BE(33n << 20n, 2); return h; }],
};

export async function serve(port = 0, tls, bind = '127.0.0.1') {
  const log = { closes: {}, headers: {}, pongs: [], bytes: 0, trace: {}, stray: [] }; // closes：各路径收到的客户端关闭帧；trace：网址带 ?名字 的连接，服务端这边看到的经过
  const http = tls ? createSecure(tls) : createServer();
  http.on('request', (q, r) => {
    const u = new URL(q.url, 'http://x');
    if (u.pathname === '/slow') { let i = 0; r.write(`${u.search.slice(1)}\n`); const t = setInterval(() => { if (++i < 8) r.write(`${u.search.slice(1)}\n`); else { clearInterval(t); r.end(); } }, 4); r.on('close', () => clearInterval(t)); return; } // 分 8 次给，好在中途取消
    if (u.pathname === '/bye') { r.writeHead(200, { 'Content-Length': 2 }); r.end('ok'); setTimeout(() => q.socket.end(), 5); return; } // 没说要关，却马上就关
    log.headers[u.pathname.slice(1)] = q.headers; r.statusCode = 403; r.end('这里不给连');
  });
  http.on('upgrade', (q, sock) => {
    const url = new URL(q.url, 'http://x'), path = url.pathname.slice(1);
    log.headers[path] = q.headers;
    sock.on('error', () => {});
    if (url.search) { const t = (log.trace[url.search.slice(1)] = [['请求到了', Date.now()]]), at = k => (...a) => t.push([k, Date.now(), ...a.map(String)]); sock.on('data', d => at('收到')(d.length)).on('end', at('客户端先关')).on('error', at('出错')).on('close', at('关了')); }
    if (path === 'refuse') return void sock.end('HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n');
    if (path === 'busy') { sock.write('HTTP/1.1 503 Busy\r\nContent-Length: 0\r\n\r\n'); sock.on('data', d => log.stray.push(d.toString().split('\r\n')[0])); setTimeout(() => sock.end(), 5); return; } // 拒绝之后晚一点才关：这中间又有请求走这条连接的话，记进 stray
    if (path === 'silent') return;
    if (path === 'garbage') return void sock.end('SSH-2.0-OpenSSH_9.9\r\n');
    const accept = createHash('sha1').update(q.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
    const pick = path === 'mute' ? '' : path === 'odd' ? 'nobody.asked' : (q.headers['sec-websocket-protocol'] ?? '').split(/, */).at(-1);
    const hello = Buffer.from(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: WebSocket\r\nconnection: ${path === 'multi' ? 'keep-alive, ' : ''}Upgrade\r\nSec-WebSocket-Accept: ${path === 'forged' ? 'AAAA' : accept}\r\n${pick ? `Sec-WebSocket-Protocol: ${pick}\r\n` : ''}\r\n`);
    const text = s => sock.write(frame(1, s));
    let buf = Buffer.alloc(0), parts = [], kind = 0;
    sock.on('data', d => {
      log.bytes += d.length;
      buf = Buffer.concat([buf, d]);
      for (;;) {
        if (buf.length < 6) return;
        let n = buf[1] & 127, at = 2;
        if (!(buf[1] & 128)) return void sock.destroy(); // 客户端必须带掩码
        if (n === 126) { n = buf.readUInt16BE(2); at = 4; } else if (n === 127) { if (buf.length < 14) return; n = Number(buf.readBigUInt64BE(2)); at = 10; }
        if (buf.length < at + 4 + n) return;
        const key = buf.subarray(at, at + 4), body = Buffer.from(buf.subarray(at + 4, at + 4 + n)), op = buf[0] & 15;
        for (let i = 0; i < n; i++) body[i] ^= key[i & 3];
        buf = buf.subarray(at + 4 + n);
        if (op === 8) {
          (log.closes[path] ??= []).push(n ? [body.readUInt16BE(0), body.subarray(2).toString()] : [1005, '']);
          if (path === 'deaf') return; // 收到了也不应
          return void sock.end(frame(8, body));
        }
        if (op === 10) { log.pongs.push(body.toString()); continue; }
        if (op) kind = op;
        parts.push(body);
        const all = Buffer.concat(parts), s = all.toString();
        parts = [];
        if (kind === 1 && s === '!bye') sock.write(frame(8, shut(4001, '服务端：再见')));
        else if (kind === 1 && s === '!drop') sock.destroy();
        else if (kind === 1 && s === '!ping') { sock.write(Buffer.concat([frame(9, '在吗'), frame(1, '分', { fin: false }), frame(9, ''), frame(0, '片', { fin: false }), frame(0, '了')])); }
        else if (kind === 1 && s === '!bare') sock.write(frame(8));
        else if (kind === 1 && s.startsWith('!flood ')) for (let i = 0; i < Number(s.slice(7)); i++) text(`第 ${i} 条`);
        else if (path !== 'sink') sock.write(frame(kind, all));
      }
    });
    if (path === 'glued') sock.write(Buffer.concat([hello, frame(1, '和握手粘在一个包里')]));
    else if (path === 'drip' || path === 'drip1') { let i = path === 'drip' ? 16 : 0; const all = Buffer.concat([hello, frame(1, '一个字节一个字节来 🌊')]), t = setInterval(() => { if (i < all.length) sock.write(all.subarray(i, ++i)); else clearInterval(t); }, 1); sock.setNoDelay(true); sock.write(all.subarray(0, i)); }
    else sock.write(hello);
    if (path === 'huge') sock.write(frame(2, Buffer.alloc(33 << 20)));
    if (path === 'idle') setTimeout(() => text('还在'), 65000).unref();
    if (BAD[path]) sock.write(BAD[path][1]());
  });
  await new Promise(r => http.listen(port, bind, r));
  return { port: http.address().port, log, close: () => { http.closeAllConnections(); http.close(); } };
}
if (process.argv[1] === import.meta.filename) {
  const [port, cert, key] = process.argv.slice(2), s = await serve(Number(port), cert ? { cert: readFileSync(cert), key: readFileSync(key) } : undefined);
  console.log('好了', s.port);
}
