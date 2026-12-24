import { shallowRef } from 'vue';

export interface Packet {
  id: number;
  method: 'GET' | 'POST' | 'PUT' | 'DELETE';
  url: string;
  status: number;
  ms: number;
}
const HOSTS = ['接口.example.com', 'cdn.example.com', '图片.example.com'];
export const make = (id: number): Packet => ({ id, method: id % 5 ? 'GET' : 'POST', url: `${HOSTS[id % 3]}/v1/items/${id}`, status: id % 17 ? 200 : 404, ms: (id * 37) % 900 });

/** 整表用 shallowRef：2 万行逐行做响应式既慢又没用，换数组就够了 */
export const packets = shallowRef<readonly Packet[]>(Array.from({ length: 20000 }, (_, i) => make(i)));
export function append(n: number) {
  const at = packets.value.length;
  packets.value = packets.value.concat(Array.from({ length: n }, (_, i) => make(at + i)));
}
export const clear = () => { packets.value = []; };
export function replacePackets(next: readonly Packet[]) { packets.value = next; }
export const formatCurl = (p: Packet) => `curl -X ${p.method} -H "Accept: application/json" "tls://${p.url}"`;
export const formatPayload = (p: Packet) => JSON.stringify({ id: p.id, ok: p.status < 400, status: p.status, latencyMs: p.ms, target: p.url }, null, 2);
export function parseCaptureJson(raw: string): Packet[] | null {
  try {
    const arr = JSON.parse(raw);
    if (!Array.isArray(arr)) return null;
    return arr
      .filter(x => x && typeof x.url === 'string')
      .map((x, i) => ({
        id: typeof x.id === 'number' ? x.id : i,
        method: x.method === 'POST' || x.method === 'PUT' || x.method === 'DELETE' ? x.method : 'GET',
        url: String(x.url),
        status: typeof x.status === 'number' ? x.status : 200,
        ms: typeof x.ms === 'number' ? x.ms : 0,
      }));
  } catch {
    return null;
  }
}
