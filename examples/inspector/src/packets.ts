import { shallowRef } from 'vue';

export interface Packet {
  id: number;
  method: 'GET' | 'POST';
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
