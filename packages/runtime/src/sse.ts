// 同构流式协议解析器（WHATWG Server-Sent Events & NDJSON / JSON Lines）：
// 在嵌入式 QuickJS-NG 单文件发布态与 Node 24（kuaw dev）下 100% 同构运行；
// 消费者提前 break 退出 for await 循环或触发 AbortSignal 时，自动 cancel 底层 ReadableStream 并即时关闭系统套接字。

export interface SseMessage {
  /** 事件名（未显式指定 event: 字段时默认为 "message"） */
  readonly event: string;
  /** 事件数据载荷（多行 data: 自动以 "\n" 拼接） */
  readonly data: string;
  /** 最近一次有效的事件 ID（id: 字段） */
  readonly id?: string;
  /** 服务端建议的重连间隔毫秒数（retry: 字段） */
  readonly retry?: number;
}

export type ByteStreamSource = Response | ReadableStream<Uint8Array> | AsyncIterable<Uint8Array>;

interface StreamReaderLike {
  read(): Promise<{ value?: Uint8Array; done: boolean }>;
  cancel(reason?: unknown): Promise<unknown>;
  releaseLock(): void;
}

function openByteReader(source: ByteStreamSource): {
  next(): Promise<{ value?: Uint8Array; done: boolean }>;
  close(abort: boolean, reason?: unknown): Promise<void>;
} {
  const maybeResp = source as Response;
  const stream: any = typeof maybeResp === 'object' && maybeResp !== null && 'headers' in maybeResp && 'body' in maybeResp
    ? maybeResp.body
    : source;
  if (!stream) throw TypeError('流式响应体为空（Response.body 为 null）');

  if (typeof stream.getReader === 'function') {
    const reader = stream.getReader() as StreamReaderLike;
    return {
      next: () => reader.read(),
      async close(abort, reason) {
        if (abort) {
          try { await reader.cancel(reason); } catch {}
        }
        try { reader.releaseLock(); } catch {}
      },
    };
  }

  if (typeof stream[Symbol.asyncIterator] === 'function') {
    const it = (stream as AsyncIterable<Uint8Array>)[Symbol.asyncIterator]();
    return {
      next: () => it.next() as Promise<{ value?: Uint8Array; done: boolean }>,
      async close(abort) {
        if (abort && typeof it.return === 'function') {
          try { await it.return(); } catch {}
        }
      },
    };
  }

  throw TypeError('不支持的字节流数据源：需传入 Response、ReadableStream<Uint8Array> 或 AsyncIterable<Uint8Array>');
}

/**
 * 流式解析 Server-Sent Events（`text/event-stream`），严格遵循 WHATWG SSE 行规范：
 * - 无损支持跨 TCP 分片的多字节 UTF-8 与跨块 `\r\n` / `\r` / `\n` 行边界；
 * - 自动忽略 `: keep-alive` 注释行与首字节 UTF-8 BOM，支持多行 `data:` 合并、`event:`、`id:` 与 `retry:`；
 * - 退出 `for await` 循环或 `signal.abort()` 时自动取消底层流并立即关闭原生连接。
 */
export async function* parseSse(
  source: ByteStreamSource,
  options?: { signal?: AbortSignal },
): AsyncGenerator<SseMessage, void, undefined> {
  const sig = options?.signal;
  if (sig?.aborted) throw sig.reason ?? Object.assign(Error('请求已中止'), { name: 'AbortError' });

  const reader = openByteReader(source);
  const decoder = new TextDecoder('utf-8');
  const onAbort = () => { void reader.close(true, sig?.reason); };
  sig?.addEventListener('abort', onAbort);

  let buf = '';
  let pendingCr = false;
  let firstLine = true;
  let eventType = '';
  let dataLines: string[] = [];
  let hasData = false;
  let lastId: string | undefined;
  let retryMs: number | undefined;
  let reachedEof = false;

  const consumeLine = (rawLine: string): SseMessage | null => {
    let line = rawLine;
    if (firstLine) {
      firstLine = false;
      if (line.charCodeAt(0) === 0xfeff) line = line.slice(1);
    }
    if (line === '') {
      if (!hasData) {
        eventType = '';
        return null;
      }
      const msg: SseMessage = {
        event: eventType || 'message',
        data: dataLines.join('\n'),
        ...(lastId !== undefined ? { id: lastId } : {}),
        ...(retryMs !== undefined ? { retry: retryMs } : {}),
      };
      eventType = '';
      dataLines = [];
      hasData = false;
      retryMs = undefined;
      return msg;
    }
    if (line.charCodeAt(0) === 58 /* ':' */) return null;
    const col = line.indexOf(':');
    const field = col >= 0 ? line.slice(0, col) : line;
    const val = col >= 0 ? (line.charCodeAt(col + 1) === 32 ? line.slice(col + 2) : line.slice(col + 1)) : '';
    if (field === 'data') {
      dataLines.push(val);
      hasData = true;
    } else if (field === 'event') {
      eventType = val;
    } else if (field === 'id') {
      if (!val.includes('\0')) lastId = val;
    } else if (field === 'retry') {
      if (/^\d+$/.test(val)) retryMs = Number(val);
    }
    return null;
  };

  try {
    for (;;) {
      if (sig?.aborted) throw sig.reason ?? Object.assign(Error('请求已中止'), { name: 'AbortError' });
      const { value, done } = await reader.next();
      let piece = done ? decoder.decode() : (value ? decoder.decode(value, { stream: true }) : '');
      if (pendingCr) {
        pendingCr = false;
        piece = piece.startsWith('\n') ? `\r\n${piece.slice(1)}` : `\r${piece}`;
      }
      if (!done && piece.endsWith('\r')) {
        pendingCr = true;
        piece = piece.slice(0, -1);
      }
      if (piece) {
        buf += piece;
        let idx = 0;
        for (;;) {
          let nl = -1, step = 1;
          for (let i = idx; i < buf.length; i++) {
            const c = buf.charCodeAt(i);
            if (c === 10 /* \n */) { nl = i; step = 1; break; }
            if (c === 13 /* \r */) {
              nl = i;
              step = i + 1 < buf.length && buf.charCodeAt(i + 1) === 10 ? 2 : 1;
              break;
            }
          }
          if (nl < 0) break;
          const msg = consumeLine(buf.slice(idx, nl));
          idx = nl + step;
          if (msg) yield msg;
        }
        if (idx > 0) buf = buf.slice(idx);
      }
      if (done) {
        reachedEof = true;
        break;
      }
    }
  } finally {
    sig?.removeEventListener('abort', onAbort);
    await reader.close(!reachedEof, sig?.reason);
  }
}

/**
 * 流式解析 NDJSON / JSON Lines（`application/x-ndjson`），逐行反序列化为类型化对象 `T`：
 * - 跨分块自动续接多字节 UTF-8，跳过空行；
 * - 退出 `for await` 循环或 `signal.abort()` 时自动取消底层流并立即关闭原生连接。
 */
export async function* parseNdjson<T = unknown>(
  source: ByteStreamSource,
  options?: { signal?: AbortSignal },
): AsyncGenerator<T, void, undefined> {
  const sig = options?.signal;
  if (sig?.aborted) throw sig.reason ?? Object.assign(Error('请求已中止'), { name: 'AbortError' });

  const reader = openByteReader(source);
  const decoder = new TextDecoder('utf-8');
  const onAbort = () => { void reader.close(true, sig?.reason); };
  sig?.addEventListener('abort', onAbort);

  let buf = '';
  let reachedEof = false;
  try {
    for (;;) {
      if (sig?.aborted) throw sig.reason ?? Object.assign(Error('请求已中止'), { name: 'AbortError' });
      const { value, done } = await reader.next();
      buf += done ? decoder.decode() : (value ? decoder.decode(value, { stream: true }) : '');
      let start = 0;
      for (;;) {
        const nl = buf.indexOf('\n', start);
        if (nl < 0) break;
        const line = buf.slice(start, nl).trim();
        start = nl + 1;
        if (line) yield JSON.parse(line) as T;
      }
      if (start > 0) buf = buf.slice(start);
      if (done) {
        const tail = buf.trim();
        buf = '';
        reachedEof = true;
        if (tail) yield JSON.parse(tail) as T;
        break;
      }
    }
  } finally {
    sig?.removeEventListener('abort', onAbort);
    await reader.close(!reachedEof, sig?.reason);
  }
}
