// 应用的 JS 压缩之后再放进程序，每个应用省一百多 KB。C 那边在 native/core/inflate.c 解开。
import { deflateRawSync } from 'node:zlib';

/** 1 个字节的 1（JS 源码不会以它开头，没压缩的旧格式照样认得出）+ 4 个字节的原长度 + deflate 数据 */
export function packJs(js: Buffer): Buffer {
  const z = deflateRawSync(js, { level: 9, memLevel: 9 });
  if (z.length + 5 >= js.length) return js;
  const head = Buffer.alloc(5);
  head[0] = 1;
  head.writeUInt32LE(js.length, 1);
  return Buffer.concat([head, z]);
}
